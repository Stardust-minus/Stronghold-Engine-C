/* =========================================================================
 * net_stack.c — High-Performance Zero-Dependency C23 Network Packet Stack
 *
 * Implements:
 *   A. SIMD WebSocket RFC 6455 codec + strict RFC 3629 UTF-8 validator
 *   B. Zero-copy wsLanes ring-buffer merger & ReplayLog (ShLaneBundle)
 *   C. Zero-GC flat-arena stateTransport / stateDelta engine (ShStateDelta)
 *   D. Cluster link binary codec, zero-alloc frame inspector & rate limiter
 * ========================================================================= */

#include "stronghold/sh_net.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__AVX2__)
#  include <immintrin.h>
#endif

/* =========================================================================
 * Internal Utilities
 * ========================================================================= */

static inline uint16_t read_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
            (uint32_t)p[3];
}

static inline uint64_t read_be64(const uint8_t *p) {
    return ((uint64_t)p[0] << 56) |
           ((uint64_t)p[1] << 48) |
           ((uint64_t)p[2] << 40) |
           ((uint64_t)p[3] << 32) |
           ((uint64_t)p[4] << 24) |
           ((uint64_t)p[5] << 16) |
           ((uint64_t)p[6] << 8)  |
            (uint64_t)p[7];
}

static inline void write_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static inline void write_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8)  & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static inline void write_be64(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)(v >> 56);
    p[1] = (uint8_t)((v >> 48) & 0xFFu);
    p[2] = (uint8_t)((v >> 40) & 0xFFu);
    p[3] = (uint8_t)((v >> 32) & 0xFFu);
    p[4] = (uint8_t)((v >> 24) & 0xFFu);
    p[5] = (uint8_t)((v >> 16) & 0xFFu);
    p[6] = (uint8_t)((v >> 8)  & 0xFFu);
    p[7] = (uint8_t)(v & 0xFFu);
}

static inline uint64_t splitmix64(uint64_t x) {
    x += UINT64_C(0x9e3779b97f4a7c15);
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static inline uint64_t fnv1a_bytes(const uint8_t *p, size_t n, uint64_t h) {
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

static inline uint64_t hash_bytes64(const uint8_t *p, size_t n) {
    uint64_t h = UINT64_C(0xcbf29ce484222325) ^ ((uint64_t)n * UINT64_C(0x9e3779b97f4a7c15));
    size_t i = 0;
    while (i + 8u <= n) {
        uint64_t w;
        memcpy(&w, p + i, 8u);
        h ^= w;
        h *= UINT64_C(0x100000001b3);
        h ^= h >> 33;
        i += 8u;
    }
    if (i < n) {
        h = fnv1a_bytes(p + i, n - i, h);
    }
    return splitmix64(h);
}

static inline size_t u64_dec_len(uint64_t v) {
    size_t n = 1;
    while (v >= 10u) {
        v /= 10u;
        n++;
    }
    return n;
}

static inline size_t write_u64_dec(uint8_t *out, uint64_t v) {
    uint8_t tmp[24];
    size_t n = 0;
    do {
        tmp[n++] = (uint8_t)('0' + (v % 10u));
        v /= 10u;
    } while (v > 0u);
    for (size_t i = 0; i < n; i++) {
        out[i] = tmp[n - 1u - i];
    }
    return n;
}

static inline uint32_t next_pow2_u32(uint32_t v) {
    if (v <= 1u) return 1u;
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    return v + 1u;
}

/* =========================================================================
 * A. SIMD WebSocket RFC 6455 Codec + Fast UTF-8 Validator
 * ========================================================================= */

SH_API void sh_ws_mask_inplace_scalar(uint8_t *buf, size_t len, uint32_t mask_key) {
    if (!buf || len == 0u || mask_key == 0u) return;
    uint8_t mk[4] = {
        (uint8_t)(mask_key >> 24),
        (uint8_t)((mask_key >> 16) & 0xFFu),
        (uint8_t)((mask_key >> 8)  & 0xFFu),
        (uint8_t)(mask_key & 0xFFu)
    };
    for (size_t i = 0; i < len; i++) {
        buf[i] ^= mk[i & 3u];
    }
}

SH_API void sh_ws_mask_inplace(uint8_t *buf, size_t len, uint32_t mask_key) {
    if (!buf || len == 0u || mask_key == 0u) return;
    uint8_t mk[4] = {
        (uint8_t)(mask_key >> 24),
        (uint8_t)((mask_key >> 16) & 0xFFu),
        (uint8_t)((mask_key >> 8)  & 0xFFu),
        (uint8_t)(mask_key & 0xFFu)
    };
    size_t i = 0;

#if defined(__AVX2__)
    if (len >= 32u) {
        uint32_t m32;
        memcpy(&m32, mk, 4u);
        __m256i vmask = _mm256_set1_epi32((int32_t)m32);
        while (i + 128u <= len) {
            __m256i v0 = _mm256_loadu_si256((const __m256i *)(const void *)(buf + i));
            __m256i v1 = _mm256_loadu_si256((const __m256i *)(const void *)(buf + i + 32u));
            __m256i v2 = _mm256_loadu_si256((const __m256i *)(const void *)(buf + i + 64u));
            __m256i v3 = _mm256_loadu_si256((const __m256i *)(const void *)(buf + i + 96u));
            _mm256_storeu_si256((__m256i *)(void *)(buf + i),       _mm256_xor_si256(v0, vmask));
            _mm256_storeu_si256((__m256i *)(void *)(buf + i + 32u), _mm256_xor_si256(v1, vmask));
            _mm256_storeu_si256((__m256i *)(void *)(buf + i + 64u), _mm256_xor_si256(v2, vmask));
            _mm256_storeu_si256((__m256i *)(void *)(buf + i + 96u), _mm256_xor_si256(v3, vmask));
            i += 128u;
        }
        while (i + 32u <= len) {
            __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)(buf + i));
            _mm256_storeu_si256((__m256i *)(void *)(buf + i), _mm256_xor_si256(v, vmask));
            i += 32u;
        }
    }
#endif

    if (i + 8u <= len) {
        uint8_t mk8[8] = { mk[0], mk[1], mk[2], mk[3], mk[0], mk[1], mk[2], mk[3] };
        uint64_t m64;
        memcpy(&m64, mk8, 8u);
        while (i + 8u <= len) {
            uint64_t w;
            memcpy(&w, buf + i, 8u);
            w ^= m64;
            memcpy(buf + i, &w, 8u);
            i += 8u;
        }
    }
    for (; i < len; i++) {
        buf[i] ^= mk[i & 3u];
    }
}

SH_API ShWsStatus sh_ws_parse_frame(
    const uint8_t *in, size_t in_len, size_t max_payload, ShWsFrame *out)
{
    if (!out) return SH_WS_ERR_PROTO;
    memset(out, 0, sizeof(*out));
    if (!in || in_len < 2u) return SH_WS_NEED_MORE;

    uint8_t b0 = in[0];
    uint8_t b1 = in[1];

    bool fin = (b0 & 0x80u) != 0u;
    uint8_t rsv = (uint8_t)(
        (((b0 >> 6) & 1u) << 0) | /* bit 0 = RSV1 */
        (((b0 >> 5) & 1u) << 1) | /* bit 1 = RSV2 */
        (((b0 >> 4) & 1u) << 2)); /* bit 2 = RSV3 */
    uint8_t opcode = (uint8_t)(b0 & 0x0Fu);
    bool masked = (b1 & 0x80u) != 0u;
    uint8_t len7 = (uint8_t)(b1 & 0x7Fu);

    /* Reject RSV2/RSV3 */
    if ((rsv & (SH_WS_RSV2_BIT | SH_WS_RSV3_BIT)) != 0u) {
        return SH_WS_ERR_PROTO;
    }

    /* Validate opcode per RFC 6455 */
    bool is_ctrl = (opcode >= 0x8u);
    switch (opcode) {
        case SH_WS_OP_CONT:
        case SH_WS_OP_TEXT:
        case SH_WS_OP_BIN:
        case SH_WS_OP_CLOSE:
        case SH_WS_OP_PING:
        case SH_WS_OP_PONG:
            break;
        default:
            return SH_WS_ERR_PROTO;
    }

    /* Control frames must not be fragmented, compressed, or > 125 bytes */
    if (is_ctrl) {
        if (!fin || (rsv & SH_WS_RSV1_BIT) != 0u || len7 > 125u) {
            return SH_WS_ERR_PROTO;
        }
    }

    size_t hdr_len = 2u;
    uint64_t payload_len = len7;

    if (len7 == 126u) {
        if (in_len < 4u) return SH_WS_NEED_MORE;
        payload_len = read_be16(in + 2u);
        if (payload_len < 126u) return SH_WS_ERR_PROTO; /* non-minimal encoding */
        hdr_len = 4u;
    } else if (len7 == 127u) {
        if (in_len < 10u) return SH_WS_NEED_MORE;
        payload_len = read_be64(in + 2u);
        if ((payload_len & (UINT64_C(1) << 63)) != 0u || payload_len < 65536u) {
            return SH_WS_ERR_PROTO; /* MSB set or non-minimal */
        }
        hdr_len = 10u;
    }

    if (max_payload > 0u && payload_len > (uint64_t)max_payload) {
        out->fin = fin;
        out->rsv = rsv;
        out->opcode = opcode;
        out->masked = masked;
        out->payload_len = payload_len;
        return SH_WS_ERR_TOO_LARGE;
    }

    uint32_t mask_key = 0u;
    if (masked) {
        if (in_len < hdr_len + 4u) return SH_WS_NEED_MORE;
        mask_key = read_be32(in + hdr_len);
        hdr_len += 4u;
    }

    out->fin = fin;
    out->rsv = rsv;
    out->opcode = opcode;
    out->masked = masked;
    out->mask_key = mask_key;
    out->header_len = hdr_len;
    out->payload_len = payload_len;

    if (payload_len > (uint64_t)(in_len - hdr_len)) {
        return SH_WS_NEED_MORE;
    }

    out->payload_ptr = in + hdr_len;
    out->total_len = hdr_len + (size_t)payload_len;
    return SH_WS_OK;
}

SH_API size_t sh_ws_encode_header(
    uint8_t *out, uint8_t opcode, bool fin, bool rsv1, uint64_t payload_len)
{
    if (!out) return 0u;
    out[0] = (uint8_t)((fin ? 0x80u : 0u) | (rsv1 ? 0x40u : 0u) | (opcode & 0x0Fu));
    if (payload_len < 126u) {
        out[1] = (uint8_t)payload_len;
        return 2u;
    }
    if (payload_len <= 65535u) {
        out[1] = 126u;
        write_be16(out + 2u, (uint16_t)payload_len);
        return 4u;
    }
    out[1] = 127u;
    write_be64(out + 2u, payload_len);
    return 10u;
}

SH_API size_t sh_ws_frame_encode(
    uint8_t *out, size_t out_cap, uint8_t opcode, bool fin, bool rsv1,
    const uint8_t *payload, size_t payload_len)
{
    if (!out) return 0u;
    size_t hdr_len = (payload_len < 126u) ? 2u : (payload_len <= 65535u ? 4u : 10u);
    if (payload_len > SIZE_MAX - hdr_len || hdr_len + payload_len > out_cap) return 0u;
    sh_ws_encode_header(out, opcode, fin, rsv1, (uint64_t)payload_len);
    if (payload_len > 0u && payload) {
        memcpy(out + hdr_len, payload, payload_len);
    }
    return hdr_len + payload_len;
}

SH_API size_t sh_ws_frame_encode_masked(
    uint8_t *out, size_t out_cap, uint8_t opcode, bool fin, bool rsv1,
    uint32_t mask_key, const uint8_t *payload, size_t payload_len)
{
    if (!out) return 0u;
    size_t base_hdr = (payload_len < 126u) ? 2u : (payload_len <= 65535u ? 4u : 10u);
    size_t hdr_len = base_hdr + 4u;
    if (payload_len > SIZE_MAX - hdr_len || hdr_len + payload_len > out_cap) return 0u;
    sh_ws_encode_header(out, opcode, fin, rsv1, (uint64_t)payload_len);
    out[1] |= 0x80u;
    write_be32(out + base_hdr, mask_key);
    if (payload_len > 0u && payload) {
        memcpy(out + hdr_len, payload, payload_len);
        sh_ws_mask_inplace(out + hdr_len, payload_len, mask_key);
    }
    return hdr_len + payload_len;
}

static inline bool utf8_step_multibyte(const uint8_t *buf, size_t len, size_t *idx) {
    size_t i = *idx;
    uint8_t c0 = buf[i];
    if (c0 < 0xC2u) {
        /* 0x80..0xBF unexpected continuation, 0xC0..0xC1 overlong 2-byte */
        return false;
    }
    if (c0 <= 0xDFu) {
        if (i + 1u >= len) return false;
        if ((buf[i + 1u] & 0xC0u) != 0x80u) return false;
        *idx = i + 2u;
        return true;
    }
    if (c0 <= 0xEFu) {
        if (i + 2u >= len) return false;
        uint8_t c1 = buf[i + 1u];
        uint8_t c2 = buf[i + 2u];
        if ((c2 & 0xC0u) != 0x80u) return false;
        if (c0 == 0xE0u) {
            if (c1 < 0xA0u || c1 > 0xBFu) return false; /* overlong */
        } else if (c0 == 0xEDu) {
            if (c1 < 0x80u || c1 > 0x9Fu) return false; /* UTF-16 surrogates */
        } else {
            if ((c1 & 0xC0u) != 0x80u) return false;
        }
        *idx = i + 3u;
        return true;
    }
    if (c0 <= 0xF4u) {
        if (i + 3u >= len) return false;
        uint8_t c1 = buf[i + 1u];
        uint8_t c2 = buf[i + 2u];
        uint8_t c3 = buf[i + 3u];
        if (((c2 & 0xC0u) != 0x80u) || ((c3 & 0xC0u) != 0x80u)) return false;
        if (c0 == 0xF0u) {
            if (c1 < 0x90u || c1 > 0xBFu) return false; /* overlong */
        } else if (c0 == 0xF4u) {
            if (c1 < 0x80u || c1 > 0x8Fu) return false; /* > U+10FFFF */
        } else {
            if ((c1 & 0xC0u) != 0x80u) return false;
        }
        *idx = i + 4u;
        return true;
    }
    return false;
}

SH_API bool sh_utf8_valid_scalar(const uint8_t *buf, size_t len) {
    if (!buf && len > 0u) return false;
    size_t i = 0u;
    while (i < len) {
        if (buf[i] < 0x80u) {
            i++;
            continue;
        }
        if (!utf8_step_multibyte(buf, len, &i)) return false;
    }
    return true;
}

SH_API bool sh_utf8_valid(const uint8_t *buf, size_t len) {
    if (!buf && len > 0u) return false;
    size_t i = 0u;
    while (i < len) {
#if defined(__AVX2__)
        while (i + 64u <= len) {
            __m256i v0 = _mm256_loadu_si256((const __m256i *)(const void *)(buf + i));
            __m256i v1 = _mm256_loadu_si256((const __m256i *)(const void *)(buf + i + 32u));
            __m256i vor = _mm256_or_si256(v0, v1);
            if (_mm256_movemask_epi8(vor) != 0) break;
            i += 64u;
        }
        while (i + 32u <= len) {
            __m256i v0 = _mm256_loadu_si256((const __m256i *)(const void *)(buf + i));
            if (_mm256_movemask_epi8(v0) != 0) break;
            i += 32u;
        }
#endif
        while (i + 8u <= len) {
            uint64_t w;
            memcpy(&w, buf + i, 8u);
            if ((w & UINT64_C(0x8080808080808080)) != 0u) break;
            i += 8u;
        }
        while (i < len && buf[i] < 0x80u) {
            i++;
        }
        if (i >= len) break;
        if (!utf8_step_multibyte(buf, len, &i)) return false;
    }
    return true;
}

/* =========================================================================
 * B. Zero-Copy wsLanes Ring-Buffer Merger & ReplayLog (ShLaneBundle)
 * ========================================================================= */

SH_API bool sh_lane_split(
    const uint8_t *in, size_t len,
    uint64_t *out_seq, const uint8_t **out_payload, size_t *out_payload_len)
{
    if (!in || !out_seq || !out_payload || !out_payload_len) return false;
    size_t end = len < (SH_LANE_MAX_SEQ_DIGITS + 1u) ? len : (SH_LANE_MAX_SEQ_DIGITS + 1u);
    uint64_t seq = 0u;
    size_t i = 0u;
    for (; i < end; i++) {
        uint8_t c = in[i];
        if (c == (uint8_t)'|') break;
        if (c < (uint8_t)'0' || c > (uint8_t)'9') return false;
        seq = seq * 10u + (uint64_t)(c - (uint8_t)'0');
    }
    if (i == 0u || i == end) return false;
    *out_seq = seq;
    *out_payload = in + i + 1u;
    *out_payload_len = len - (i + 1u);
    return true;
}

SH_API size_t sh_lane_format_ack(uint8_t *out, size_t out_cap, uint64_t ack_seq) {
    if (!out) return 0u;
    size_t dlen = u64_dec_len(ack_seq);
    /* `0|{"ack":` (9) + digits + `}` (1) */
    size_t total = 10u + dlen;
    if (total > out_cap) return 0u;
    memcpy(out, "0|{\"ack\":", 9u);
    write_u64_dec(out + 9u, ack_seq);
    out[9u + dlen] = (uint8_t)'}';
    return total;
}

static void replay_ring_clear(ShReplayRing *r) {
    r->data_head = 0u;
    r->data_tail = 0u;
    r->data_wrap = 0u;
    r->payload_bytes = 0u;
    r->ent_head = 0u;
    r->ent_count = 0u;
}

static void replay_ring_pop_front(ShReplayRing *r) {
    if (r->ent_count == 0u) return;
    ShReplayEntry *e = &r->entries[r->ent_head];
    uint32_t old_off = e->offset;
    r->payload_bytes -= e->length;
    r->ent_head = (r->ent_head + 1u) & (r->ent_cap - 1u);
    r->ent_count--;
    if (r->ent_count == 0u) {
        r->data_head = 0u;
        r->data_tail = 0u;
        r->data_wrap = 0u;
    } else {
        uint32_t new_off = r->entries[r->ent_head].offset;
        if (r->data_wrap > 0u && new_off < old_off) {
            r->data_wrap = 0u;
        }
        r->data_head = new_off;
    }
}

static bool replay_ring_grow_entries(ShReplayRing *r) {
    uint32_t new_cap = (r->ent_cap == 0u) ? 16u : (r->ent_cap * 2u);
    ShReplayEntry *ne = (ShReplayEntry *)malloc((size_t)new_cap * sizeof(ShReplayEntry));
    if (!ne) return false;
    if (r->ent_count > 0u) {
        uint32_t mask = r->ent_cap - 1u;
        for (uint32_t i = 0; i < r->ent_count; i++) {
            ne[i] = r->entries[(r->ent_head + i) & mask];
        }
    }
    free(r->entries);
    r->entries = ne;
    r->ent_cap = new_cap;
    r->ent_head = 0u;
    return true;
}

static bool replay_ring_grow_data(ShReplayRing *r, uint32_t need_len) {
    uint32_t min_cap = r->payload_bytes + need_len;
    if (min_cap < 2048u) min_cap = 2048u;
    uint32_t new_cap = next_pow2_u32(min_cap);
    if (new_cap < r->data_cap * 2u && r->data_cap < r->max_bytes * 2u) {
        new_cap = r->data_cap * 2u;
    }
    if (new_cap > r->max_bytes * 2u && min_cap <= r->max_bytes * 2u) {
        new_cap = r->max_bytes * 2u;
    }
    uint8_t *nd = (uint8_t *)malloc((size_t)new_cap);
    if (!nd) return false;
    uint32_t cursor = 0u;
    if (r->ent_count > 0u) {
        uint32_t mask = r->ent_cap - 1u;
        for (uint32_t i = 0; i < r->ent_count; i++) {
            ShReplayEntry *e = &r->entries[(r->ent_head + i) & mask];
            memcpy(nd + cursor, r->data + e->offset, e->length);
            e->offset = cursor;
            cursor += e->length;
        }
    }
    free(r->data);
    r->data = nd;
    r->data_cap = new_cap;
    r->data_head = 0u;
    r->data_tail = cursor;
    r->data_wrap = 0u;
    return true;
}

static bool replay_ring_push(
    ShReplayRing *r, uint64_t seq, const uint8_t *frame, size_t frame_len,
    uint64_t now_ms, uint32_t flags)
{
    /* Match shared/lanes.js ReplayLog.add(): frame > max_bytes clears ring */
    if (frame_len > (size_t)r->max_bytes) {
        replay_ring_clear(r);
        return true;
    }
    uint32_t flen = (uint32_t)frame_len;

    /* Evict expired or over-budget entries in O(1) each */
    while (r->ent_count > 0u) {
        const ShReplayEntry *oldest = &r->entries[r->ent_head];
        bool expired = (now_ms >= oldest->at_ms) && ((now_ms - oldest->at_ms) > (uint64_t)r->ttl_ms);
        bool over_budget = (r->payload_bytes + flen > r->max_bytes);
        if (!expired && !over_budget) break;
        replay_ring_pop_front(r);
    }

    if (r->ent_count >= r->ent_cap) {
        if (!replay_ring_grow_entries(r)) return false;
    }

    uint32_t write_off = 0u;
    if (r->data_cap == 0u) {
        if (!replay_ring_grow_data(r, flen)) return false;
        write_off = r->data_tail;
        r->data_tail += flen;
    } else if (r->data_wrap == 0u) {
        /* Linear region [data_head .. data_tail) */
        if (r->data_cap - r->data_tail >= flen) {
            write_off = r->data_tail;
            r->data_tail += flen;
        } else if (r->data_head >= flen && r->ent_count > 0u) {
            r->data_wrap = r->data_tail;
            write_off = 0u;
            r->data_tail = flen;
        } else {
            if (!replay_ring_grow_data(r, flen)) return false;
            write_off = r->data_tail;
            r->data_tail += flen;
        }
    } else {
        /* Wrapped regions [data_head..data_wrap) and [0..data_tail) */
        if (r->data_head >= r->data_tail && (r->data_head - r->data_tail) >= flen) {
            write_off = r->data_tail;
            r->data_tail += flen;
        } else {
            if (!replay_ring_grow_data(r, flen)) return false;
            write_off = r->data_tail;
            r->data_tail += flen;
        }
    }

    if (flen > 0u) {
        memcpy(r->data + write_off, frame, flen);
    }
    uint32_t tail_idx = (r->ent_head + r->ent_count) & (r->ent_cap - 1u);
    r->entries[tail_idx] = (ShReplayEntry){
        .seq    = seq,
        .at_ms  = now_ms,
        .offset = write_off,
        .length = flen,
        .flags  = flags
    };
    r->ent_count++;
    r->payload_bytes += flen;
    return true;
}

static bool lane_pending_rehash(ShLaneBundle *b, uint32_t new_cap) {
    ShLanePendingSlot *nt = (ShLanePendingSlot *)calloc((size_t)new_cap, sizeof(ShLanePendingSlot));
    if (!nt) return false;
    uint32_t nmask = new_cap - 1u;
    if (b->pending_tab) {
        for (uint32_t i = 0; i < b->pending_cap; i++) {
            if (b->pending_tab[i].state == 1u) {
                uint32_t h = (uint32_t)splitmix64(b->pending_tab[i].seq) & nmask;
                while (nt[h].state == 1u) {
                    h = (h + 1u) & nmask;
                }
                nt[h] = b->pending_tab[i];
            }
        }
        free(b->pending_tab);
    }
    b->pending_tab = nt;
    b->pending_cap = new_cap;
    b->pending_tombstones = 0u;
    return true;
}

static ShLanePendingSlot *lane_pending_find(ShLaneBundle *b, uint64_t seq) {
    if (!b->pending_tab || b->pending_count == 0u) return NULL;
    uint32_t mask = b->pending_cap - 1u;
    uint32_t h = (uint32_t)splitmix64(seq) & mask;
    for (uint32_t probe = 0; probe < b->pending_cap; probe++) {
        ShLanePendingSlot *s = &b->pending_tab[h];
        if (s->state == 0u) return NULL;
        if (s->state == 1u && s->seq == seq) return s;
        h = (h + 1u) & mask;
    }
    return NULL;
}

static int lane_pending_insert(ShLaneBundle *b, uint64_t seq, const uint8_t *payload, size_t len) {
    if (lane_pending_find(b, seq) != NULL) return 0; /* already buffered */
    if (b->pending_count + 1u > b->max_pending ||
        b->pending_bytes + len > b->max_pending_bytes) {
        return SH_LANE_ERR_BACKLOG;
    }
    if (b->pending_cap == 0u) {
        if (!lane_pending_rehash(b, 32u)) return SH_LANE_ERR_OOM;
    } else if ((b->pending_count + b->pending_tombstones + 1u) * 4u > b->pending_cap * 3u) {
        uint32_t next_cap = (b->pending_count * 2u >= b->pending_cap) ? (b->pending_cap * 2u) : b->pending_cap;
        if (!lane_pending_rehash(b, next_cap)) return SH_LANE_ERR_OOM;
    }

    uint8_t *copy = NULL;
    if (len > 0u) {
        copy = (uint8_t *)malloc(len);
        if (!copy) return SH_LANE_ERR_OOM;
        memcpy(copy, payload, len);
    }

    uint32_t mask = b->pending_cap - 1u;
    uint32_t h = (uint32_t)splitmix64(seq) & mask;
    ShLanePendingSlot *first_tomb = NULL;
    for (;;) {
        ShLanePendingSlot *s = &b->pending_tab[h];
        if (s->state == 0u) {
            ShLanePendingSlot *dst = first_tomb ? first_tomb : s;
            if (dst->state == 2u) b->pending_tombstones--;
            dst->seq = seq;
            dst->data = copy;
            dst->len = (uint32_t)len;
            dst->state = 1u;
            b->pending_count++;
            b->pending_bytes += len;
            return 0;
        }
        if (s->state == 2u && !first_tomb) {
            first_tomb = s;
        }
        h = (h + 1u) & mask;
    }
}

static bool lane_check_gap(const ShLaneBundle *b) {
    if (b->pending_count == 0u) return false;
    uint64_t need = b->merged_seq + 1u;
    for (uint32_t i = 0; i < SH_MAX_LANES; i++) {
        if (b->lanes[i].active && b->lanes[i].last_rx_seq < need) {
            return false;
        }
    }
    return true;
}

SH_API void sh_lane_bundle_init(ShLaneBundle *bundle) {
    if (!bundle) return;
    memset(bundle, 0, sizeof(*bundle));
    bundle->tx_sync_epoch = 1u;
    bundle->replay.max_bytes = SH_LANE_REPLAY_BYTES;
    bundle->replay.ttl_ms = SH_LANE_REPLAY_MS;
    bundle->max_pending = SH_LANE_MAX_PENDING;
    bundle->max_pending_bytes = SH_LANE_MAX_PENDING_BYTES;
}

SH_API void sh_lane_bundle_destroy(ShLaneBundle *bundle) {
    if (!bundle) return;
    free(bundle->replay.data);
    free(bundle->replay.entries);
    if (bundle->pending_tab) {
        for (uint32_t i = 0; i < bundle->pending_cap; i++) {
            if (bundle->pending_tab[i].state == 1u) {
                free(bundle->pending_tab[i].data);
            }
        }
        free(bundle->pending_tab);
    }
    memset(bundle, 0, sizeof(*bundle));
}

SH_API int sh_lane_add(ShLaneBundle *bundle, int slot_idx, uint64_t now_ms) {
    if (!bundle) return SH_LANE_ERR_ARGS;
    int chosen = -1;
    if (slot_idx >= 0) {
        if (slot_idx >= (int)SH_MAX_LANES) return SH_LANE_ERR_ARGS;
        if (bundle->lanes[slot_idx].active) return SH_LANE_ERR_FULL;
        chosen = slot_idx;
    } else {
        for (int i = 0; i < (int)SH_MAX_LANES; i++) {
            if (!bundle->lanes[i].active) {
                chosen = i;
                break;
            }
        }
        if (chosen < 0) return SH_LANE_ERR_FULL;
    }

    ShLaneSlot *s = &bundle->lanes[chosen];
    memset(s, 0, sizeof(*s));
    s->active = true;
    s->last_activity_ms = now_ms;
    /* A lane joining before any TX shares tx_sync_epoch; mid-stream join starts desynced until replay completes */
    s->sync_epoch = (bundle->out_seq == 0u) ? bundle->tx_sync_epoch : 0u;
    bundle->active_lanes++;
    return chosen;
}

SH_API ShLaneStatus sh_lane_remove(ShLaneBundle *bundle, int lane_idx) {
    if (!bundle || lane_idx < 0 || lane_idx >= (int)SH_MAX_LANES) return SH_LANE_ERR_ARGS;
    if (!bundle->lanes[lane_idx].active) return SH_LANE_OK;
    bundle->lanes[lane_idx].active = false;
    bundle->lanes[lane_idx].last_rx_seq = 0u;
    if (bundle->active_lanes > 0u) bundle->active_lanes--;
    return lane_check_gap(bundle) ? SH_LANE_ERR_GAP : SH_LANE_OK;
}

SH_API void sh_lane_sync_all(ShLaneBundle *bundle) {
    if (!bundle) return;
    bundle->tx_sync_epoch++;
    if (bundle->tx_sync_epoch == 0u) bundle->tx_sync_epoch = 1u;
    for (uint32_t i = 0; i < SH_MAX_LANES; i++) {
        if (bundle->lanes[i].active) {
            bundle->lanes[i].sync_epoch = bundle->tx_sync_epoch;
        }
    }
}

SH_API bool sh_lane_all_synced(const ShLaneBundle *bundle) {
    if (!bundle || bundle->active_lanes == 0u) return false;
    for (uint32_t i = 0; i < SH_MAX_LANES; i++) {
        if (bundle->lanes[i].active && bundle->lanes[i].sync_epoch != bundle->tx_sync_epoch) {
            return false;
        }
    }
    return true;
}

SH_API ShLaneStatus sh_lane_tx_prepare(
    ShLaneBundle *bundle,
    const uint8_t *payload, size_t payload_len,
    uint64_t now_ms,
    bool wrap_ws_frame, bool ws_rsv1, uint32_t replay_flags,
    uint8_t *out_frame_buf, size_t out_cap,
    size_t *out_len)
{
    if (!bundle || !out_frame_buf || !out_len || (!payload && payload_len > 0u)) {
        return SH_LANE_ERR_ARGS;
    }
    uint64_t seq = bundle->out_seq + 1u;
    size_t seq_digits = u64_dec_len(seq);
    size_t prefix_len = seq_digits + 1u; /* `<seq>|` */
    if (payload_len > SIZE_MAX - prefix_len) return SH_LANE_ERR_BUF_SMALL;
    size_t lane_frame_len = prefix_len + payload_len;
    size_t ws_hdr_len = 0u;
    if (wrap_ws_frame) {
        ws_hdr_len = (lane_frame_len < 126u) ? 2u : (lane_frame_len <= 65535u ? 4u : 10u);
    }
    if (lane_frame_len > SIZE_MAX - ws_hdr_len || ws_hdr_len + lane_frame_len > out_cap) {
        return SH_LANE_ERR_BUF_SMALL;
    }

    if (wrap_ws_frame) {
        sh_ws_encode_header(out_frame_buf, SH_WS_OP_TEXT, true, ws_rsv1, (uint64_t)lane_frame_len);
    }
    uint8_t *lane_ptr = out_frame_buf + ws_hdr_len;
    write_u64_dec(lane_ptr, seq);
    lane_ptr[seq_digits] = (uint8_t)'|';
    if (payload_len > 0u) {
        memcpy(lane_ptr + prefix_len, payload, payload_len);
    }

    if (!replay_ring_push(&bundle->replay, seq, lane_ptr, lane_frame_len, now_ms, replay_flags)) {
        return SH_LANE_ERR_OOM;
    }

    bundle->out_seq = seq;
    *out_len = ws_hdr_len + lane_frame_len;
    return SH_LANE_OK;
}

SH_API uint32_t sh_lane_replay_after(
    ShLaneBundle *bundle, uint64_t ack_seq, uint64_t now_ms,
    ShLaneReplayFn cb, void *ctx)
{
    if (!bundle || !cb) return 0u;
    ShReplayRing *r = &bundle->replay;
    if (now_ms > 0u) {
        while (r->ent_count > 0u) {
            const ShReplayEntry *oldest = &r->entries[r->ent_head];
            if (now_ms >= oldest->at_ms && (now_ms - oldest->at_ms) > (uint64_t)r->ttl_ms) {
                replay_ring_pop_front(r);
            } else {
                break;
            }
        }
    }
    if (r->ent_count == 0u) return 0u;

    /* Binary search for first index i in [0..ent_count) with seq > ack_seq */
    uint32_t mask = r->ent_cap - 1u;
    uint32_t lo = 0u, hi = r->ent_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        const ShReplayEntry *e = &r->entries[(r->ent_head + mid) & mask];
        if (e->seq <= ack_seq) lo = mid + 1u;
        else hi = mid;
    }

    uint32_t replayed = 0u;
    for (uint32_t i = lo; i < r->ent_count; i++) {
        const ShReplayEntry *e = &r->entries[(r->ent_head + i) & mask];
        cb(e->seq, r->data + e->offset, (size_t)e->length, e->flags, ctx);
        replayed++;
    }
    return replayed;
}

SH_API ShLaneStatus sh_lane_rx(
    ShLaneBundle *bundle, int lane_idx,
    const uint8_t *raw, size_t raw_len, uint64_t now_ms,
    ShLaneDeliverFn deliver_cb, void *deliver_ctx)
{
    if (!bundle || lane_idx < 0 || lane_idx >= (int)SH_MAX_LANES || !bundle->lanes[lane_idx].active) {
        return SH_LANE_ERR_ARGS;
    }
    ShLaneSlot *lane = &bundle->lanes[lane_idx];
    lane->waiting_pong = false;
    lane->last_activity_ms = now_ms;

    uint64_t seq = 0u;
    const uint8_t *payload = NULL;
    size_t payload_len = 0u;
    if (!sh_lane_split(raw, raw_len, &seq, &payload, &payload_len)) {
        return SH_LANE_ERR_FRAME;
    }

    /* seq == 0 is a lane control frame (never delivered) */
    if (seq == 0u) return SH_LANE_OK;

    /* Strict monotonic increase per lane */
    if (seq <= lane->last_rx_seq) return SH_LANE_ERR_ORDER;
    lane->last_rx_seq = seq;

    /* Duplicate already delivered */
    if (seq <= bundle->merged_seq) {
        return lane_check_gap(bundle) ? SH_LANE_ERR_GAP : SH_LANE_OK;
    }

    /* Out-of-order future frame */
    if (seq > bundle->merged_seq + 1u) {
        int rc = lane_pending_insert(bundle, seq, payload, payload_len);
        if (rc != 0) return (ShLaneStatus)rc;
        return lane_check_gap(bundle) ? SH_LANE_ERR_GAP : SH_LANE_OK;
    }

    /* In-order delivery: deliver immediately zero-copy, then drain contiguous pending */
    bundle->merged_seq = seq;
    if (deliver_cb) {
        deliver_cb(seq, payload, payload_len, deliver_ctx);
    }

    while (bundle->pending_count > 0u) {
        ShLanePendingSlot *next = lane_pending_find(bundle, bundle->merged_seq + 1u);
        if (!next) break;
        uint64_t nseq = next->seq;
        uint8_t *ndata = next->data;
        uint32_t nlen = next->len;
        next->data = NULL;
        next->len = 0u;
        next->state = 2u; /* tombstone */
        bundle->pending_count--;
        bundle->pending_tombstones++;
        bundle->pending_bytes -= (size_t)nlen;
        bundle->merged_seq = nseq;
        if (deliver_cb) {
            deliver_cb(nseq, ndata, (size_t)nlen, deliver_ctx);
        }
        free(ndata);
    }

    if (bundle->pending_count == 0u && bundle->pending_tombstones > 0u && bundle->pending_tab) {
        memset(bundle->pending_tab, 0, (size_t)bundle->pending_cap * sizeof(ShLanePendingSlot));
        bundle->pending_tombstones = 0u;
    }

    return lane_check_gap(bundle) ? SH_LANE_ERR_GAP : SH_LANE_OK;
}

/* =========================================================================
 * C. Exact stateTransport / stateDelta Zero-GC C Arena Engine (ShStateDelta)
 * ========================================================================= */

static inline bool json_is_ws(uint8_t c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline size_t json_skip_ws(const uint8_t *s, size_t n, size_t i) {
    while (i < n && json_is_ws(s[i])) i++;
    return i;
}

/* Fast-skips a JSON string starting at opening '"'; returns index after closing '"', or SIZE_MAX on error. */
static inline size_t json_skip_string(const uint8_t *s, size_t n, size_t i) {
    if (i >= n || s[i] != (uint8_t)'"') return SIZE_MAX;
    i++;
    while (i < n) {
        uint8_t c = s[i];
        if (c == (uint8_t)'"') return i + 1u;
        if (c == (uint8_t)'\\') {
            i += 2u;
            if (i > n) return SIZE_MAX;
            continue;
        }
        if (c < 0x20u) return SIZE_MAX;
        i++;
    }
    return SIZE_MAX;
}

/* Fast-skips any JSON value starting at i; returns index right after value, or SIZE_MAX on error. */
static size_t json_skip_value(const uint8_t *s, size_t n, size_t i) {
    i = json_skip_ws(s, n, i);
    if (i >= n) return SIZE_MAX;
    uint8_t c = s[i];
    if (c == (uint8_t)'"') {
        return json_skip_string(s, n, i);
    }
    if (c == (uint8_t)'{' || c == (uint8_t)'[') {
        uint32_t depth = 1u;
        i++;
        while (i < n && depth > 0u) {
            uint8_t ch = s[i];
            if (ch == (uint8_t)'"') {
                i = json_skip_string(s, n, i);
                if (i == SIZE_MAX) return SIZE_MAX;
                continue;
            }
            if (ch == (uint8_t)'{' || ch == (uint8_t)'[') {
                depth++;
            } else if (ch == (uint8_t)'}' || ch == (uint8_t)']') {
                depth--;
            }
            i++;
        }
        return (depth == 0u) ? i : SIZE_MAX;
    }
    /* Primitive: number / true / false / null */
    size_t start = i;
    while (i < n) {
        uint8_t ch = s[i];
        if (ch == (uint8_t)',' || ch == (uint8_t)'}' || ch == (uint8_t)']' || json_is_ws(ch)) break;
        i++;
    }
    return (i > start) ? i : SIZE_MAX;
}

SH_API uint64_t sh_json_hash_ignore_server_now(const uint8_t *json, size_t len) {
    if (!json || len == 0u) return 0u;
    size_t i = json_skip_ws(json, len, 0u);
    if (i >= len || json[i] != (uint8_t)'{') {
        return hash_bytes64(json, len);
    }
    i = json_skip_ws(json, len, i + 1u);

    uint64_t h = UINT64_C(0xcbf29ce484222325);
    if (i < len && json[i] == (uint8_t)'}') {
        return splitmix64(h ^ UINT64_C(0x7b7d));
    }

    while (i < len) {
        if (json[i] != (uint8_t)'"') return hash_bytes64(json, len);
        size_t key_start = i;
        size_t key_end = json_skip_string(json, len, i);
        if (key_end == SIZE_MAX) return hash_bytes64(json, len);
        size_t key_len = key_end - key_start; /* includes quotes */

        i = json_skip_ws(json, len, key_end);
        if (i >= len || json[i] != (uint8_t)':') return hash_bytes64(json, len);
        i = json_skip_ws(json, len, i + 1u);

        size_t val_start = i;
        size_t val_end = json_skip_value(json, len, i);
        if (val_end == SIZE_MAX) return hash_bytes64(json, len);
        size_t val_len = val_end - val_start;

        bool is_server_now = (key_len == 11u && memcmp(json + key_start, "\"serverNow\"", 11u) == 0);
        if (!is_server_now) {
            h = fnv1a_bytes(json + key_start, key_len, h);
            h ^= (uint64_t)':';
            h *= UINT64_C(0x100000001b3);
            h = fnv1a_bytes(json + val_start, val_len, h);
            h ^= (uint64_t)',';
            h *= UINT64_C(0x100000001b3);
        }

        i = json_skip_ws(json, len, val_end);
        if (i >= len) return hash_bytes64(json, len);
        if (json[i] == (uint8_t)'}') {
            return splitmix64(h);
        }
        if (json[i] != (uint8_t)',') return hash_bytes64(json, len);
        i = json_skip_ws(json, len, i + 1u);
    }
    return hash_bytes64(json, len);
}

/* ---- Flat-Arena JSON DOM ---- */

#define SH_JTYPE_NULL   0u
#define SH_JTYPE_FALSE  1u
#define SH_JTYPE_TRUE   2u
#define SH_JTYPE_NUMBER 3u
#define SH_JTYPE_STRING 4u
#define SH_JTYPE_ARRAY  5u
#define SH_JTYPE_OBJECT 6u

#define SH_JFLAG_DECODED_STR    0x01u
#define SH_JFLAG_HAS_UNSAFE_KEY 0x02u

#define SH_JSON_PARSE_MAX_DEPTH 256u
#define SH_OBJ_HASH_THRESHOLD   12u

typedef struct ShJsonNode {
    uint8_t  type;
    uint8_t  flags;
    uint8_t  max_sub_depth; /* 0 for leaf/empty, saturates at 255 */
    uint8_t  _pad;
    uint32_t raw_off;
    uint32_t raw_len;
    union {
        double num_val;
        struct {
            uint32_t off; /* if SH_JFLAG_DECODED_STR: into str_buf, else into raw json */
            uint32_t len;
        } str;
        struct {
            uint32_t first_child; /* index into arena->children */
            uint32_t count;       /* elements (array) or key-val pairs (object) */
            uint32_t hash_off;    /* index into arena->obj_hash (UINT32_MAX if none) */
            uint32_t hash_mask;   /* (pow2_size - 1) */
        } col;
    } u;
    uint64_t hash;
} ShJsonNode;

typedef struct ShSnapArena {
    ShJsonNode *nodes;
    uint32_t    node_count;
    uint32_t    node_cap;
    uint32_t   *children;
    uint32_t    child_count;
    uint32_t    child_cap;
    uint8_t    *str_buf;
    uint32_t    str_len;
    uint32_t    str_cap;
    uint32_t   *obj_hash;    /* stores pair index + 1 (0 = empty) */
    uint32_t    obj_hash_len;
    uint32_t    obj_hash_cap;
    uint32_t    root_idx;
} ShSnapArena;

static void snap_arena_destroy(ShSnapArena *a) {
    if (!a) return;
    free(a->nodes);
    free(a->children);
    free(a->str_buf);
    free(a->obj_hash);
    memset(a, 0, sizeof(*a));
}

static inline const uint8_t *jnode_str_ptr(
    const ShSnapArena *a, const uint8_t *raw, const ShJsonNode *n, uint32_t *out_len)
{
    *out_len = n->u.str.len;
    if ((n->flags & SH_JFLAG_DECODED_STR) != 0u) {
        return a->str_buf + n->u.str.off;
    }
    return raw + n->u.str.off;
}

static inline bool jkey_is_unsafe(const uint8_t *s, uint32_t len) {
    if (len == 9u && memcmp(s, "__proto__", 9u) == 0) return true;
    if (len == 9u && memcmp(s, "prototype", 9u) == 0) return true;
    if (len == 11u && memcmp(s, "constructor", 11u) == 0) return true;
    return false;
}

static bool arena_reserve_nodes(ShSnapArena *a, uint32_t add) {
    if (a->node_count + add <= a->node_cap) return true;
    uint32_t nc = (a->node_cap == 0u) ? 64u : a->node_cap * 2u;
    while (nc < a->node_count + add) nc *= 2u;
    ShJsonNode *p = (ShJsonNode *)realloc(a->nodes, (size_t)nc * sizeof(ShJsonNode));
    if (!p) return false;
    a->nodes = p;
    a->node_cap = nc;
    return true;
}

static bool arena_reserve_children(ShSnapArena *a, uint32_t add) {
    if (a->child_count + add <= a->child_cap) return true;
    uint32_t nc = (a->child_cap == 0u) ? 64u : a->child_cap * 2u;
    while (nc < a->child_count + add) nc *= 2u;
    uint32_t *p = (uint32_t *)realloc(a->children, (size_t)nc * sizeof(uint32_t));
    if (!p) return false;
    a->children = p;
    a->child_cap = nc;
    return true;
}

static bool arena_reserve_str(ShSnapArena *a, uint32_t add) {
    if (a->str_len + add <= a->str_cap) return true;
    uint32_t nc = (a->str_cap == 0u) ? 256u : a->str_cap * 2u;
    while (nc < a->str_len + add) nc *= 2u;
    uint8_t *p = (uint8_t *)realloc(a->str_buf, (size_t)nc);
    if (!p) return false;
    a->str_buf = p;
    a->str_cap = nc;
    return true;
}

static bool arena_reserve_obj_hash(ShSnapArena *a, uint32_t add) {
    if (a->obj_hash_len + add <= a->obj_hash_cap) return true;
    uint32_t nc = (a->obj_hash_cap == 0u) ? 64u : a->obj_hash_cap * 2u;
    while (nc < a->obj_hash_len + add) nc *= 2u;
    uint32_t *p = (uint32_t *)realloc(a->obj_hash, (size_t)nc * sizeof(uint32_t));
    if (!p) return false;
    a->obj_hash = p;
    a->obj_hash_cap = nc;
    return true;
}

typedef struct JsonParser {
    const uint8_t *src;
    size_t         len;
    size_t         pos;
    ShSnapArena   *arena;
    uint32_t      *tmp_children;
    uint32_t       tmp_cap;
    uint32_t       tmp_top;
    bool           oom;
} JsonParser;

static bool jp_push_tmp(JsonParser *jp, uint32_t idx) {
    if (jp->tmp_top >= jp->tmp_cap) {
        uint32_t nc = (jp->tmp_cap == 0u) ? 128u : jp->tmp_cap * 2u;
        uint32_t *p = (uint32_t *)realloc(jp->tmp_children, (size_t)nc * sizeof(uint32_t));
        if (!p) { jp->oom = true; return false; }
        jp->tmp_children = p;
        jp->tmp_cap = nc;
    }
    jp->tmp_children[jp->tmp_top++] = idx;
    return true;
}

static int hex_val(uint8_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_hex4(const uint8_t *s, size_t n, size_t pos, uint32_t *out) {
    if (pos + 4u > n) return false;
    int h0 = hex_val(s[pos]);
    int h1 = hex_val(s[pos + 1u]);
    int h2 = hex_val(s[pos + 2u]);
    int h3 = hex_val(s[pos + 3u]);
    if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) return false;
    *out = ((uint32_t)h0 << 12) | ((uint32_t)h1 << 8) | ((uint32_t)h2 << 4) | (uint32_t)h3;
    return true;
}

static bool append_utf8_cp(ShSnapArena *a, uint32_t cp) {
    if (!arena_reserve_str(a, 4u)) return false;
    if (cp <= 0x7Fu) {
        a->str_buf[a->str_len++] = (uint8_t)cp;
    } else if (cp <= 0x7FFu) {
        a->str_buf[a->str_len++] = (uint8_t)(0xC0u | (cp >> 6));
        a->str_buf[a->str_len++] = (uint8_t)(0x80u | (cp & 0x3Fu));
    } else if (cp <= 0xFFFFu) {
        a->str_buf[a->str_len++] = (uint8_t)(0xE0u | (cp >> 12));
        a->str_buf[a->str_len++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        a->str_buf[a->str_len++] = (uint8_t)(0x80u | (cp & 0x3Fu));
    } else if (cp <= 0x10FFFFu) {
        a->str_buf[a->str_len++] = (uint8_t)(0xF0u | (cp >> 18));
        a->str_buf[a->str_len++] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
        a->str_buf[a->str_len++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        a->str_buf[a->str_len++] = (uint8_t)(0x80u | (cp & 0x3Fu));
    } else {
        return false;
    }
    return true;
}

static uint32_t jp_parse_string(JsonParser *jp) {
    const uint8_t *s = jp->src;
    size_t n = jp->len;
    size_t start = jp->pos;
    if (start >= n || s[start] != (uint8_t)'"') return UINT32_MAX;
    size_t i = start + 1u;
    bool has_esc = false;
    while (i < n) {
        uint8_t c = s[i];
        if (c == (uint8_t)'"') break;
        if (c == (uint8_t)'\\') {
            has_esc = true;
            break;
        }
        if (c < 0x20u) return UINT32_MAX;
        i++;
    }

    if (!arena_reserve_nodes(jp->arena, 1u)) { jp->oom = true; return UINT32_MAX; }
    uint32_t idx = jp->arena->node_count++;
    ShJsonNode *node = &jp->arena->nodes[idx];
    memset(node, 0, sizeof(*node));
    node->type = SH_JTYPE_STRING;
    node->raw_off = (uint32_t)start;

    if (!has_esc) {
        if (i >= n || s[i] != (uint8_t)'"') return UINT32_MAX;
        uint32_t slen = (uint32_t)(i - (start + 1u));
        node->raw_len = (uint32_t)((i + 1u) - start);
        node->u.str.off = (uint32_t)(start + 1u);
        node->u.str.len = slen;
        node->hash = hash_bytes64(s + start + 1u, slen) ^ UINT64_C(0x535452494e470001);
        jp->pos = i + 1u;
        return idx;
    }

    /* Decode string with escapes into str_buf */
    uint32_t dec_start = jp->arena->str_len;
    size_t prefix = i - (start + 1u);
    if (prefix > 0u) {
        if (!arena_reserve_str(jp->arena, (uint32_t)prefix)) { jp->oom = true; return UINT32_MAX; }
        memcpy(jp->arena->str_buf + jp->arena->str_len, s + start + 1u, prefix);
        jp->arena->str_len += (uint32_t)prefix;
    }

    while (i < n) {
        uint8_t c = s[i];
        if (c == (uint8_t)'"') {
            node->flags = SH_JFLAG_DECODED_STR;
            node->raw_len = (uint32_t)((i + 1u) - start);
            node->u.str.off = dec_start;
            node->u.str.len = jp->arena->str_len - dec_start;
            node->hash = hash_bytes64(jp->arena->str_buf + dec_start, node->u.str.len)
                       ^ UINT64_C(0x535452494e470001);
            jp->pos = i + 1u;
            return idx;
        }
        if (c == (uint8_t)'\\') {
            i++;
            if (i >= n) return UINT32_MAX;
            uint8_t esc = s[i++];
            uint8_t out_c = 0u;
            switch (esc) {
                case '"':  out_c = '"';  break;
                case '\\': out_c = '\\'; break;
                case '/':  out_c = '/';  break;
                case 'b':  out_c = '\b'; break;
                case 'f':  out_c = '\f'; break;
                case 'n':  out_c = '\n'; break;
                case 'r':  out_c = '\r'; break;
                case 't':  out_c = '\t'; break;
                case 'u': {
                    uint32_t u1 = 0u;
                    if (!parse_hex4(s, n, i, &u1)) return UINT32_MAX;
                    i += 4u;
                    uint32_t cp = u1;
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                        if (i + 6u <= n && s[i] == '\\' && s[i + 1u] == 'u') {
                            uint32_t u2 = 0u;
                            if (parse_hex4(s, n, i + 2u, &u2) && u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                                cp = 0x10000u + (((u1 - 0xD800u) << 10) | (u2 - 0xDC00u));
                                i += 6u;
                            }
                        }
                    }
                    if (!append_utf8_cp(jp->arena, cp)) { jp->oom = true; return UINT32_MAX; }
                    continue;
                }
                default:
                    return UINT32_MAX;
            }
            if (!arena_reserve_str(jp->arena, 1u)) { jp->oom = true; return UINT32_MAX; }
            jp->arena->str_buf[jp->arena->str_len++] = out_c;
            continue;
        }
        if (c < 0x20u) return UINT32_MAX;
        if (!arena_reserve_str(jp->arena, 1u)) { jp->oom = true; return UINT32_MAX; }
        jp->arena->str_buf[jp->arena->str_len++] = c;
        i++;
    }
    return UINT32_MAX;
}

static uint32_t jp_parse_number(JsonParser *jp) {
    const uint8_t *s = jp->src;
    size_t n = jp->len;
    size_t start = jp->pos;
    size_t i = start;

    bool neg = false;
    if (i < n && s[i] == (uint8_t)'-') {
        neg = true;
        i++;
    }
    if (i >= n) return UINT32_MAX;

    uint64_t int_acc = 0u;
    size_t int_digits = 0u;
    if (s[i] == (uint8_t)'0') {
        i++;
        int_digits = 1u;
    } else if (s[i] >= (uint8_t)'1' && s[i] <= (uint8_t)'9') {
        while (i < n && s[i] >= (uint8_t)'0' && s[i] <= (uint8_t)'9') {
            if (int_digits < 15u) {
                int_acc = int_acc * 10u + (uint64_t)(s[i] - (uint8_t)'0');
            }
            int_digits++;
            i++;
        }
    } else {
        return UINT32_MAX;
    }

    bool is_float = false;
    if (i < n && s[i] == (uint8_t)'.') {
        is_float = true;
        i++;
        if (i >= n || s[i] < (uint8_t)'0' || s[i] > (uint8_t)'9') return UINT32_MAX;
        while (i < n && s[i] >= (uint8_t)'0' && s[i] <= (uint8_t)'9') i++;
    }
    if (i < n && (s[i] == (uint8_t)'e' || s[i] == (uint8_t)'E')) {
        is_float = true;
        i++;
        if (i < n && (s[i] == (uint8_t)'+' || s[i] == (uint8_t)'-')) i++;
        if (i >= n || s[i] < (uint8_t)'0' || s[i] > (uint8_t)'9') return UINT32_MAX;
        while (i < n && s[i] >= (uint8_t)'0' && s[i] <= (uint8_t)'9') i++;
    }

    double val = 0.0;
    if (!is_float && int_digits <= 15u) {
        val = neg ? -(double)int_acc : (double)int_acc;
        if (val == 0.0) val = 0.0; /* normalize -0.0 */
    } else {
        size_t num_len = i - start;
        char stack_buf[128];
        char *nbuf = stack_buf;
        if (num_len >= sizeof(stack_buf)) {
            nbuf = (char *)malloc(num_len + 1u);
            if (!nbuf) { jp->oom = true; return UINT32_MAX; }
        }
        memcpy(nbuf, s + start, num_len);
        nbuf[num_len] = '\0';
        char *endp = NULL;
        val = strtod(nbuf, &endp);
        bool ok = (endp == nbuf + num_len) && !isnan(val) && !isinf(val);
        if (nbuf != stack_buf) free(nbuf);
        if (!ok) return UINT32_MAX;
        if (val == 0.0) val = 0.0;
    }

    if (!arena_reserve_nodes(jp->arena, 1u)) { jp->oom = true; return UINT32_MAX; }
    uint32_t idx = jp->arena->node_count++;
    ShJsonNode *node = &jp->arena->nodes[idx];
    memset(node, 0, sizeof(*node));
    node->type = SH_JTYPE_NUMBER;
    node->raw_off = (uint32_t)start;
    node->raw_len = (uint32_t)(i - start);
    node->u.num_val = val;
    uint64_t bits = 0u;
    memcpy(&bits, &val, 8u);
    node->hash = splitmix64(bits ^ UINT64_C(0x4e554d4245520001));
    jp->pos = i;
    return idx;
}

static uint32_t jp_parse_value(JsonParser *jp, uint32_t depth);

static uint32_t jp_parse_array(JsonParser *jp, uint32_t depth) {
    if (depth >= SH_JSON_PARSE_MAX_DEPTH) return UINT32_MAX;
    size_t start = jp->pos;
    jp->pos = json_skip_ws(jp->src, jp->len, jp->pos + 1u);

    if (!arena_reserve_nodes(jp->arena, 1u)) { jp->oom = true; return UINT32_MAX; }
    uint32_t idx = jp->arena->node_count++;
    memset(&jp->arena->nodes[idx], 0, sizeof(ShJsonNode));
    jp->arena->nodes[idx].type = SH_JTYPE_ARRAY;
    jp->arena->nodes[idx].raw_off = (uint32_t)start;
    jp->arena->nodes[idx].u.col.hash_off = UINT32_MAX;

    if (jp->pos < jp->len && jp->src[jp->pos] == (uint8_t)']') {
        jp->pos++;
        ShJsonNode *node = &jp->arena->nodes[idx];
        node->raw_len = (uint32_t)(jp->pos - start);
        node->hash = UINT64_C(0x4152524159000001);
        return idx;
    }

    uint32_t mark = jp->tmp_top;
    for (;;) {
        uint32_t elem = jp_parse_value(jp, depth + 1u);
        if (elem == UINT32_MAX) { jp->tmp_top = mark; return UINT32_MAX; }
        if (!jp_push_tmp(jp, elem)) { jp->tmp_top = mark; return UINT32_MAX; }
        jp->pos = json_skip_ws(jp->src, jp->len, jp->pos);
        if (jp->pos >= jp->len) { jp->tmp_top = mark; return UINT32_MAX; }
        if (jp->src[jp->pos] == (uint8_t)']') {
            jp->pos++;
            break;
        }
        if (jp->src[jp->pos] != (uint8_t)',') { jp->tmp_top = mark; return UINT32_MAX; }
        jp->pos = json_skip_ws(jp->src, jp->len, jp->pos + 1u);
    }

    uint32_t count = jp->tmp_top - mark;
    if (!arena_reserve_children(jp->arena, count)) { jp->oom = true; jp->tmp_top = mark; return UINT32_MAX; }
    uint32_t first_child = jp->arena->child_count;
    memcpy(jp->arena->children + first_child, jp->tmp_children + mark, (size_t)count * sizeof(uint32_t));
    jp->arena->child_count += count;
    jp->tmp_top = mark;

    uint64_t h = UINT64_C(0x4152524159000001) ^ ((uint64_t)count * UINT64_C(0x9e3779b97f4a7c15));
    uint8_t max_sub = 0u;
    uint8_t flags = 0u;
    for (uint32_t i = 0; i < count; i++) {
        const ShJsonNode *ch = &jp->arena->nodes[jp->arena->children[first_child + i]];
        h = splitmix64(h ^ ch->hash ^ ((uint64_t)i * UINT64_C(0xbf58476d1ce4e5b9)));
        uint8_t cd = (ch->max_sub_depth < 254u) ? (uint8_t)(ch->max_sub_depth + 1u) : 255u;
        if (cd > max_sub) max_sub = cd;
        flags |= (uint8_t)(ch->flags & SH_JFLAG_HAS_UNSAFE_KEY);
    }

    ShJsonNode *node = &jp->arena->nodes[idx];
    node->flags = flags;
    node->max_sub_depth = max_sub;
    node->raw_len = (uint32_t)(jp->pos - start);
    node->u.col.first_child = first_child;
    node->u.col.count = count;
    node->hash = h;
    return idx;
}

static uint32_t jp_parse_object(JsonParser *jp, uint32_t depth) {
    if (depth >= SH_JSON_PARSE_MAX_DEPTH) return UINT32_MAX;
    size_t start = jp->pos;
    jp->pos = json_skip_ws(jp->src, jp->len, jp->pos + 1u);

    if (!arena_reserve_nodes(jp->arena, 1u)) { jp->oom = true; return UINT32_MAX; }
    uint32_t idx = jp->arena->node_count++;
    memset(&jp->arena->nodes[idx], 0, sizeof(ShJsonNode));
    jp->arena->nodes[idx].type = SH_JTYPE_OBJECT;
    jp->arena->nodes[idx].raw_off = (uint32_t)start;
    jp->arena->nodes[idx].u.col.hash_off = UINT32_MAX;

    if (jp->pos < jp->len && jp->src[jp->pos] == (uint8_t)'}') {
        jp->pos++;
        ShJsonNode *node = &jp->arena->nodes[idx];
        node->raw_len = (uint32_t)(jp->pos - start);
        node->hash = UINT64_C(0x4f424a4543540001);
        return idx;
    }

    uint32_t mark = jp->tmp_top;
    for (;;) {
        jp->pos = json_skip_ws(jp->src, jp->len, jp->pos);
        uint32_t kidx = jp_parse_string(jp);
        if (kidx == UINT32_MAX) { jp->tmp_top = mark; return UINT32_MAX; }
        jp->pos = json_skip_ws(jp->src, jp->len, jp->pos);
        if (jp->pos >= jp->len || jp->src[jp->pos] != (uint8_t)':') {
            jp->tmp_top = mark;
            return UINT32_MAX;
        }
        jp->pos = json_skip_ws(jp->src, jp->len, jp->pos + 1u);
        uint32_t vidx = jp_parse_value(jp, depth + 1u);
        if (vidx == UINT32_MAX) { jp->tmp_top = mark; return UINT32_MAX; }

        if (!jp_push_tmp(jp, kidx) || !jp_push_tmp(jp, vidx)) {
            jp->tmp_top = mark;
            return UINT32_MAX;
        }

        jp->pos = json_skip_ws(jp->src, jp->len, jp->pos);
        if (jp->pos >= jp->len) { jp->tmp_top = mark; return UINT32_MAX; }
        if (jp->src[jp->pos] == (uint8_t)'}') {
            jp->pos++;
            break;
        }
        if (jp->src[jp->pos] != (uint8_t)',') { jp->tmp_top = mark; return UINT32_MAX; }
        jp->pos = json_skip_ws(jp->src, jp->len, jp->pos + 1u);
    }

    uint32_t raw_pairs = (jp->tmp_top - mark) / 2u;
    uint32_t out_pairs = 0u;

    /* Deduplicate duplicate keys (last key wins, preserving first insertion order like JSON.parse) */
    uint32_t hash_off = UINT32_MAX;
    uint32_t hash_mask = 0u;

    if (raw_pairs > SH_OBJ_HASH_THRESHOLD) {
        uint32_t hcap = next_pow2_u32(raw_pairs * 2u);
        if (!arena_reserve_obj_hash(jp->arena, hcap)) { jp->oom = true; jp->tmp_top = mark; return UINT32_MAX; }
        hash_off = jp->arena->obj_hash_len;
        hash_mask = hcap - 1u;
        memset(jp->arena->obj_hash + hash_off, 0, (size_t)hcap * sizeof(uint32_t));
        jp->arena->obj_hash_len += hcap;

        uint32_t *ht = jp->arena->obj_hash + hash_off;
        for (uint32_t p = 0; p < raw_pairs; p++) {
            uint32_t ki = jp->tmp_children[mark + p * 2u];
            uint32_t vi = jp->tmp_children[mark + p * 2u + 1u];
            const ShJsonNode *kn = &jp->arena->nodes[ki];
            uint32_t klen = 0u;
            const uint8_t *ks = jnode_str_ptr(jp->arena, jp->src, kn, &klen);
            uint32_t slot = (uint32_t)kn->hash & hash_mask;
            bool replaced = false;
            while (ht[slot] != 0u) {
                uint32_t existing = ht[slot] - 1u;
                const ShJsonNode *ekn = &jp->arena->nodes[jp->tmp_children[mark + existing * 2u]];
                if (ekn->hash == kn->hash && ekn->u.str.len == klen) {
                    uint32_t eklen = 0u;
                    const uint8_t *eks = jnode_str_ptr(jp->arena, jp->src, ekn, &eklen);
                    if (memcmp(eks, ks, klen) == 0) {
                        jp->tmp_children[mark + existing * 2u + 1u] = vi;
                        replaced = true;
                        break;
                    }
                }
                slot = (slot + 1u) & hash_mask;
            }
            if (!replaced) {
                jp->tmp_children[mark + out_pairs * 2u] = ki;
                jp->tmp_children[mark + out_pairs * 2u + 1u] = vi;
                ht[slot] = out_pairs + 1u;
                out_pairs++;
            }
        }
    } else {
        for (uint32_t p = 0; p < raw_pairs; p++) {
            uint32_t ki = jp->tmp_children[mark + p * 2u];
            uint32_t vi = jp->tmp_children[mark + p * 2u + 1u];
            const ShJsonNode *kn = &jp->arena->nodes[ki];
            uint32_t klen = 0u;
            const uint8_t *ks = jnode_str_ptr(jp->arena, jp->src, kn, &klen);
            bool replaced = false;
            for (uint32_t q = 0; q < out_pairs; q++) {
                const ShJsonNode *ekn = &jp->arena->nodes[jp->tmp_children[mark + q * 2u]];
                if (ekn->hash == kn->hash && ekn->u.str.len == klen) {
                    uint32_t eklen = 0u;
                    const uint8_t *eks = jnode_str_ptr(jp->arena, jp->src, ekn, &eklen);
                    if (memcmp(eks, ks, klen) == 0) {
                        jp->tmp_children[mark + q * 2u + 1u] = vi;
                        replaced = true;
                        break;
                    }
                }
            }
            if (!replaced) {
                jp->tmp_children[mark + out_pairs * 2u] = ki;
                jp->tmp_children[mark + out_pairs * 2u + 1u] = vi;
                out_pairs++;
            }
        }
    }

    if (!arena_reserve_children(jp->arena, out_pairs * 2u)) {
        jp->oom = true;
        jp->tmp_top = mark;
        return UINT32_MAX;
    }
    uint32_t first_child = jp->arena->child_count;
    memcpy(jp->arena->children + first_child, jp->tmp_children + mark,
           (size_t)(out_pairs * 2u) * sizeof(uint32_t));
    jp->arena->child_count += out_pairs * 2u;
    jp->tmp_top = mark;

    uint64_t h = UINT64_C(0x4f424a4543540001) ^ ((uint64_t)out_pairs * UINT64_C(0x9e3779b97f4a7c15));
    uint8_t max_sub = 0u;
    uint8_t flags = 0u;
    for (uint32_t p = 0; p < out_pairs; p++) {
        const ShJsonNode *kn = &jp->arena->nodes[jp->arena->children[first_child + p * 2u]];
        const ShJsonNode *vn = &jp->arena->nodes[jp->arena->children[first_child + p * 2u + 1u]];
        uint32_t klen = 0u;
        const uint8_t *ks = jnode_str_ptr(jp->arena, jp->src, kn, &klen);
        if (jkey_is_unsafe(ks, klen)) {
            flags |= SH_JFLAG_HAS_UNSAFE_KEY;
        }
        flags |= (uint8_t)(vn->flags & SH_JFLAG_HAS_UNSAFE_KEY);
        uint8_t vd = (vn->max_sub_depth < 254u) ? (uint8_t)(vn->max_sub_depth + 1u) : 255u;
        if (vd > max_sub) max_sub = vd;
        /* Order-independent commutative pair mixing for objects */
        h += splitmix64(kn->hash ^ (vn->hash * UINT64_C(0x9e3779b97f4a7c15)));
    }

    ShJsonNode *node = &jp->arena->nodes[idx];
    node->flags = flags;
    node->max_sub_depth = max_sub;
    node->raw_len = (uint32_t)(jp->pos - start);
    node->u.col.first_child = first_child;
    node->u.col.count = out_pairs;
    node->u.col.hash_off = hash_off;
    node->u.col.hash_mask = hash_mask;
    node->hash = splitmix64(h);
    return idx;
}

static uint32_t jp_parse_value(JsonParser *jp, uint32_t depth) {
    jp->pos = json_skip_ws(jp->src, jp->len, jp->pos);
    if (jp->pos >= jp->len) return UINT32_MAX;
    uint8_t c = jp->src[jp->pos];
    if (c == (uint8_t)'"') return jp_parse_string(jp);
    if (c == (uint8_t)'{') return jp_parse_object(jp, depth);
    if (c == (uint8_t)'[') return jp_parse_array(jp, depth);
    if (c == (uint8_t)'-' || (c >= (uint8_t)'0' && c <= (uint8_t)'9')) return jp_parse_number(jp);

    if (c == (uint8_t)'t' && jp->pos + 4u <= jp->len && memcmp(jp->src + jp->pos, "true", 4u) == 0) {
        if (!arena_reserve_nodes(jp->arena, 1u)) { jp->oom = true; return UINT32_MAX; }
        uint32_t idx = jp->arena->node_count++;
        ShJsonNode *node = &jp->arena->nodes[idx];
        memset(node, 0, sizeof(*node));
        node->type = SH_JTYPE_TRUE;
        node->raw_off = (uint32_t)jp->pos;
        node->raw_len = 4u;
        node->hash = UINT64_C(0x5452554500000001);
        jp->pos += 4u;
        return idx;
    }
    if (c == (uint8_t)'f' && jp->pos + 5u <= jp->len && memcmp(jp->src + jp->pos, "false", 5u) == 0) {
        if (!arena_reserve_nodes(jp->arena, 1u)) { jp->oom = true; return UINT32_MAX; }
        uint32_t idx = jp->arena->node_count++;
        ShJsonNode *node = &jp->arena->nodes[idx];
        memset(node, 0, sizeof(*node));
        node->type = SH_JTYPE_FALSE;
        node->raw_off = (uint32_t)jp->pos;
        node->raw_len = 5u;
        node->hash = UINT64_C(0x46414c5345000002);
        jp->pos += 5u;
        return idx;
    }
    if (c == (uint8_t)'n' && jp->pos + 4u <= jp->len && memcmp(jp->src + jp->pos, "null", 4u) == 0) {
        if (!arena_reserve_nodes(jp->arena, 1u)) { jp->oom = true; return UINT32_MAX; }
        uint32_t idx = jp->arena->node_count++;
        ShJsonNode *node = &jp->arena->nodes[idx];
        memset(node, 0, sizeof(*node));
        node->type = SH_JTYPE_NULL;
        node->raw_off = (uint32_t)jp->pos;
        node->raw_len = 4u;
        node->hash = UINT64_C(0x4e554c4c00000003);
        jp->pos += 4u;
        return idx;
    }
    return UINT32_MAX;
}

static bool snap_arena_parse(ShSnapArena *a, const uint8_t *utf8, size_t len, bool *out_oom) {
    memset(a, 0, sizeof(*a));
    if (out_oom) *out_oom = false;
    if (!utf8 || len == 0u || !sh_utf8_valid(utf8, len)) return false;

    /* Pre-size arena heuristically from byte length to minimize reallocs */
    uint32_t est_nodes = (uint32_t)(len / 12u) + 16u;
    if (est_nodes < 32u) est_nodes = 32u;
    if (!arena_reserve_nodes(a, est_nodes) || !arena_reserve_children(a, est_nodes)) {
        if (out_oom) *out_oom = true;
        snap_arena_destroy(a);
        return false;
    }

    JsonParser jp;
    memset(&jp, 0, sizeof(jp));
    jp.src = utf8;
    jp.len = len;
    jp.arena = a;

    uint32_t root = jp_parse_value(&jp, 0u);
    free(jp.tmp_children);
    if (jp.oom) {
        if (out_oom) *out_oom = true;
        snap_arena_destroy(a);
        return false;
    }
    if (root == UINT32_MAX) {
        snap_arena_destroy(a);
        return false;
    }
    jp.pos = json_skip_ws(utf8, len, jp.pos);
    if (jp.pos != len) {
        snap_arena_destroy(a);
        return false;
    }
    a->root_idx = root;
    return true;
}

/* O(1) or linear key lookup inside a parsed JSON object node */
static uint32_t jobj_find_key(
    const ShSnapArena *a, const uint8_t *raw, const ShJsonNode *obj,
    const uint8_t *key, uint32_t key_len, uint64_t key_hash)
{
    uint32_t first = obj->u.col.first_child;
    uint32_t count = obj->u.col.count;
    if (count == 0u) return UINT32_MAX;

    if (obj->u.col.hash_off != UINT32_MAX) {
        const uint32_t *ht = a->obj_hash + obj->u.col.hash_off;
        uint32_t mask = obj->u.col.hash_mask;
        uint32_t slot = (uint32_t)key_hash & mask;
        while (ht[slot] != 0u) {
            uint32_t p = ht[slot] - 1u;
            const ShJsonNode *kn = &a->nodes[a->children[first + p * 2u]];
            if (kn->hash == key_hash && kn->u.str.len == key_len) {
                uint32_t klen2 = 0u;
                const uint8_t *ks2 = jnode_str_ptr(a, raw, kn, &klen2);
                if (memcmp(ks2, key, key_len) == 0) {
                    return a->children[first + p * 2u + 1u];
                }
            }
            slot = (slot + 1u) & mask;
        }
        return UINT32_MAX;
    }

    for (uint32_t p = 0; p < count; p++) {
        const ShJsonNode *kn = &a->nodes[a->children[first + p * 2u]];
        if (kn->hash == key_hash && kn->u.str.len == key_len) {
            uint32_t klen2 = 0u;
            const uint8_t *ks2 = jnode_str_ptr(a, raw, kn, &klen2);
            if (memcmp(ks2, key, key_len) == 0) {
                return a->children[first + p * 2u + 1u];
            }
        }
    }
    return UINT32_MAX;
}

/* Growable byte writer */
typedef struct ShBufWriter {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
    bool     fixed;    /* true if writing into caller-provided buffer */
    bool     overflow; /* cap exceeded (fixed) or OOM */
} ShBufWriter;

static inline bool bw_ensure(ShBufWriter *bw, size_t add) {
    if (bw->overflow) return false;
    if (add <= bw->cap - bw->len) return true;
    if (bw->fixed) {
        bw->overflow = true;
        return false;
    }
    size_t nc = (bw->cap == 0u) ? 512u : bw->cap * 2u;
    while (nc < bw->len + add) nc *= 2u;
    uint8_t *nb = (uint8_t *)realloc(bw->buf, nc);
    if (!nb) {
        bw->overflow = true;
        return false;
    }
    bw->buf = nb;
    bw->cap = nc;
    return true;
}

static inline void bw_put_byte(ShBufWriter *bw, uint8_t c) {
    if (!bw_ensure(bw, 1u)) return;
    bw->buf[bw->len++] = c;
}

static inline void bw_put_bytes(ShBufWriter *bw, const uint8_t *p, size_t n) {
    if (n == 0u) return;
    if (!bw_ensure(bw, n)) return;
    memcpy(bw->buf + bw->len, p, n);
    bw->len += n;
}

static inline void bw_put_u64(ShBufWriter *bw, uint64_t v) {
    if (!bw_ensure(bw, 24u)) return;
    bw->len += write_u64_dec(bw->buf + bw->len, v);
}

static void bw_put_json_string(ShBufWriter *bw, const uint8_t *s, size_t n) {
    static const char HEX[] = "0123456789abcdef";
    bw_put_byte(bw, '"');
    size_t start = 0u;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (c == '"' || c == '\\' || c < 0x20u) {
            if (i > start) bw_put_bytes(bw, s + start, i - start);
            switch (c) {
                case '"':  bw_put_bytes(bw, (const uint8_t *)"\\\"", 2u); break;
                case '\\': bw_put_bytes(bw, (const uint8_t *)"\\\\", 2u); break;
                case '\b': bw_put_bytes(bw, (const uint8_t *)"\\b",  2u); break;
                case '\f': bw_put_bytes(bw, (const uint8_t *)"\\f",  2u); break;
                case '\n': bw_put_bytes(bw, (const uint8_t *)"\\n",  2u); break;
                case '\r': bw_put_bytes(bw, (const uint8_t *)"\\r",  2u); break;
                case '\t': bw_put_bytes(bw, (const uint8_t *)"\\t",  2u); break;
                default: {
                    uint8_t uesc[6] = { '\\', 'u', '0', '0', (uint8_t)HEX[c >> 4], (uint8_t)HEX[c & 0xFu] };
                    bw_put_bytes(bw, uesc, 6u);
                    break;
                }
            }
            start = i + 1u;
        }
    }
    if (n > start) bw_put_bytes(bw, s + start, n - start);
    bw_put_byte(bw, '"');
}

/* ---- Exact diffState(before, after) matching shared/stateDelta.js ---- */

typedef struct DiffPathElem {
    bool           is_index;
    uint32_t       index;
    const uint8_t *key_ptr;
    uint32_t       key_len;
} DiffPathElem;

typedef struct DiffCtx {
    const ShSnapArena *a_arena;
    const uint8_t     *a_raw;
    const ShSnapArena *b_arena;
    const uint8_t     *b_raw;
    ShBufWriter       *bw;
    DiffPathElem       path[SH_DELTA_MAX_DEPTH + 2u];
    uint32_t           depth;
    uint32_t           op_count;
    bool               fallback_full;
} DiffCtx;

static void diff_emit(DiffCtx *ctx, const ShJsonNode *val_node, bool is_delete) {
    if (ctx->fallback_full || ctx->bw->overflow) return;
    if (ctx->op_count >= SH_DELTA_MAX_OPS || ctx->depth > SH_DELTA_MAX_DEPTH) {
        ctx->fallback_full = true;
        return;
    }
    if (ctx->op_count > 0u) bw_put_byte(ctx->bw, ',');
    bw_put_bytes(ctx->bw, (const uint8_t *)"[[", 2u);
    for (uint32_t i = 0; i < ctx->depth; i++) {
        if (i > 0u) bw_put_byte(ctx->bw, ',');
        if (ctx->path[i].is_index) {
            bw_put_u64(ctx->bw, (uint64_t)ctx->path[i].index);
        } else {
            bw_put_json_string(ctx->bw, ctx->path[i].key_ptr, ctx->path[i].key_len);
        }
    }
    if (is_delete) {
        bw_put_bytes(ctx->bw, (const uint8_t *)"]]", 2u);
    } else {
        bw_put_bytes(ctx->bw, (const uint8_t *)"],", 2u);
        bw_put_bytes(ctx->bw, ctx->b_raw + val_node->raw_off, val_node->raw_len);
        bw_put_byte(ctx->bw, ']');
    }
    ctx->op_count++;
}

static bool jnode_primitive_equal(
    const ShSnapArena *aa, const uint8_t *ar, const ShJsonNode *a,
    const ShSnapArena *ba, const uint8_t *br, const ShJsonNode *b)
{
    if (a->type != b->type) return false;
    switch (a->type) {
        case SH_JTYPE_NULL:
        case SH_JTYPE_FALSE:
        case SH_JTYPE_TRUE:
            return true;
        case SH_JTYPE_NUMBER:
            return a->u.num_val == b->u.num_val;
        case SH_JTYPE_STRING: {
            if (a->hash != b->hash || a->u.str.len != b->u.str.len) return false;
            uint32_t al = 0u, bl = 0u;
            const uint8_t *as = jnode_str_ptr(aa, ar, a, &al);
            const uint8_t *bs = jnode_str_ptr(ba, br, b, &bl);
            return memcmp(as, bs, al) == 0;
        }
        default:
            return false;
    }
}

static void diff_walk(DiffCtx *ctx, uint32_t a_idx, uint32_t b_idx) {
    if (ctx->fallback_full || ctx->bw->overflow) return;
    const ShJsonNode *a = &ctx->a_arena->nodes[a_idx];
    const ShJsonNode *b = &ctx->b_arena->nodes[b_idx];

    /* Primitive fast equality (matches JS `a === b`) */
    if (a->type < SH_JTYPE_ARRAY && b->type < SH_JTYPE_ARRAY) {
        if (jnode_primitive_equal(ctx->a_arena, ctx->a_raw, a, ctx->b_arena, ctx->b_raw, b)) {
            return;
        }
    }

    if (ctx->depth > SH_DELTA_MAX_DEPTH) {
        ctx->fallback_full = true;
        return;
    }

    /* O(1) provably exact subtree skip: byte-identical, safe keys, within MAX_DEPTH */
    if (a->type >= SH_JTYPE_ARRAY && a->type == b->type &&
        a->hash == b->hash && a->raw_len == b->raw_len &&
        ((a->flags | b->flags) & SH_JFLAG_HAS_UNSAFE_KEY) == 0u &&
        (ctx->depth + (uint32_t)a->max_sub_depth) <= SH_DELTA_MAX_DEPTH &&
        memcmp(ctx->a_raw + a->raw_off, ctx->b_raw + b->raw_off, a->raw_len) == 0) {
        return;
    }

    if (a->type == SH_JTYPE_ARRAY && b->type == SH_JTYPE_ARRAY && a->u.col.count == b->u.col.count) {
        uint32_t cnt = b->u.col.count;
        uint32_t af = a->u.col.first_child;
        uint32_t bf = b->u.col.first_child;
        for (uint32_t i = 0; i < cnt && !ctx->fallback_full && !ctx->bw->overflow; i++) {
            ctx->path[ctx->depth] = (DiffPathElem){ .is_index = true, .index = i };
            ctx->depth++;
            diff_walk(ctx, ctx->a_arena->children[af + i], ctx->b_arena->children[bf + i]);
            ctx->depth--;
        }
        return;
    }

    if (a->type == SH_JTYPE_OBJECT && b->type == SH_JTYPE_OBJECT) {
        /* 1. Deletions: keys in `a` not in `b` */
        uint32_t af = a->u.col.first_child;
        uint32_t ac = a->u.col.count;
        for (uint32_t p = 0; p < ac && !ctx->fallback_full && !ctx->bw->overflow; p++) {
            const ShJsonNode *kn = &ctx->a_arena->nodes[ctx->a_arena->children[af + p * 2u]];
            uint32_t klen = 0u;
            const uint8_t *ks = jnode_str_ptr(ctx->a_arena, ctx->a_raw, kn, &klen);
            if (jobj_find_key(ctx->b_arena, ctx->b_raw, b, ks, klen, kn->hash) != UINT32_MAX) {
                continue;
            }
            if (jkey_is_unsafe(ks, klen)) {
                ctx->fallback_full = true;
                return;
            }
            ctx->path[ctx->depth] = (DiffPathElem){ .is_index = false, .key_ptr = ks, .key_len = klen };
            ctx->depth++;
            diff_emit(ctx, NULL, true);
            ctx->depth--;
        }

        /* 2. Additions & modifications: keys in `b` */
        uint32_t bf = b->u.col.first_child;
        uint32_t bc = b->u.col.count;
        for (uint32_t p = 0; p < bc && !ctx->fallback_full && !ctx->bw->overflow; p++) {
            const ShJsonNode *kn = &ctx->b_arena->nodes[ctx->b_arena->children[bf + p * 2u]];
            uint32_t bv_idx = ctx->b_arena->children[bf + p * 2u + 1u];
            uint32_t klen = 0u;
            const uint8_t *ks = jnode_str_ptr(ctx->b_arena, ctx->b_raw, kn, &klen);
            if (jkey_is_unsafe(ks, klen)) {
                ctx->fallback_full = true;
                return;
            }
            uint32_t av_idx = jobj_find_key(ctx->a_arena, ctx->a_raw, a, ks, klen, kn->hash);
            ctx->path[ctx->depth] = (DiffPathElem){ .is_index = false, .key_ptr = ks, .key_len = klen };
            ctx->depth++;
            if (av_idx != UINT32_MAX) {
                diff_walk(ctx, av_idx, bv_idx);
            } else {
                diff_emit(ctx, &ctx->b_arena->nodes[bv_idx], false);
            }
            ctx->depth--;
        }
        return;
    }

    diff_emit(ctx, b, false);
}

/* Diffs two parsed arenas; writes `[...]` ops array into bw. */
static ShDeltaStatus diff_arenas(
    const ShSnapArena *aa, const uint8_t *ar,
    const ShSnapArena *ba, const uint8_t *br,
    ShBufWriter *bw)
{
    const ShJsonNode *ra = &aa->nodes[aa->root_idx];
    const ShJsonNode *rb = &ba->nodes[ba->root_idx];
    if (ra->type != SH_JTYPE_OBJECT || rb->type != SH_JTYPE_OBJECT) {
        return SH_DELTA_FALLBACK_FULL;
    }

    /* Top level must have matching `t` (shared/stateDelta.js line 53) */
    uint64_t t_hash = hash_bytes64((const uint8_t *)"t", 1u) ^ UINT64_C(0x535452494e470001);
    uint32_t ta = jobj_find_key(aa, ar, ra, (const uint8_t *)"t", 1u, t_hash);
    uint32_t tb = jobj_find_key(ba, br, rb, (const uint8_t *)"t", 1u, t_hash);
    if (ta == UINT32_MAX || tb == UINT32_MAX) {
        /* If both lack `t`, in JS `undefined === undefined` is true; handle both cases */
        if (ta != tb) return SH_DELTA_FALLBACK_FULL;
    } else if (!jnode_primitive_equal(aa, ar, &aa->nodes[ta], ba, br, &ba->nodes[tb])) {
        return SH_DELTA_FALLBACK_FULL;
    }

    bw_put_byte(bw, '[');
    DiffCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.a_arena = aa;
    ctx.a_raw = ar;
    ctx.b_arena = ba;
    ctx.b_raw = br;
    ctx.bw = bw;

    diff_walk(&ctx, aa->root_idx, ba->root_idx);
    bw_put_byte(bw, ']');

    if (bw->overflow) return bw->fixed ? SH_DELTA_ERR_BUF_SMALL : SH_DELTA_ERR_OOM;
    if (ctx.fallback_full) return SH_DELTA_FALLBACK_FULL;
    return SH_DELTA_OK;
}

SH_API ShDeltaStatus sh_delta_diff_json(
    const uint8_t *before_json, size_t before_len,
    const uint8_t *after_json, size_t after_len,
    uint8_t *out_patch, size_t out_cap, size_t *out_len)
{
    if (!before_json || !after_json || !out_patch || !out_len) return SH_DELTA_ERR_ARGS;
    *out_len = 0u;
    ShSnapArena a, b;
    bool oom = false;
    if (!snap_arena_parse(&a, before_json, before_len, &oom)) {
        return oom ? SH_DELTA_ERR_OOM : SH_DELTA_ERR_JSON;
    }
    if (!snap_arena_parse(&b, after_json, after_len, &oom)) {
        snap_arena_destroy(&a);
        return oom ? SH_DELTA_ERR_OOM : SH_DELTA_ERR_JSON;
    }
    ShBufWriter bw = { .buf = out_patch, .len = 0u, .cap = out_cap, .fixed = true, .overflow = false };
    ShDeltaStatus st = diff_arenas(&a, before_json, &b, after_json, &bw);
    if (st == SH_DELTA_OK) {
        *out_len = bw.len;
    }
    snap_arena_destroy(&a);
    snap_arena_destroy(&b);
    return st;
}

/* ---- ShStateDelta Refcounted Engine + Transition Cache + Batch Fanout ---- */

static const char *state_kind_str(ShStateKind kind, size_t *out_len) {
    if (kind == SH_STATE_KIND_PUBLIC) {
        *out_len = 8u;
        return "m.public";
    }
    *out_len = 9u;
    return "m.private";
}

typedef struct ShTransition {
    uint64_t prev_snap_id;
    uint8_t *wire;     /* NULL means cached fallback-to-full */
    size_t   wire_len;
} ShTransition;

typedef struct ShSnapObj {
    uint64_t      snap_id;
    uint32_t      refcount;
    ShStateKind   kind;
    bool          is_terminal;
    uint8_t      *encoded;
    size_t        encoded_len;
    uint8_t      *full_wire;
    size_t        full_wire_len;
    ShSnapArena   arena;
    ShTransition *trans;
    uint32_t      trans_count;
    uint32_t      trans_cap;
} ShSnapObj;

typedef struct ShSnapSlot {
    uint64_t   snap_id;
    ShSnapObj *obj;
    uint8_t    state; /* 0 = empty, 1 = used, 2 = tombstone */
} ShSnapSlot;

typedef struct ShSockSlot {
    uint32_t socket_id;
    uint64_t baseline[SH_STATE_KIND_COUNT];
    uint8_t  state; /* 0 = empty, 1 = used, 2 = tombstone */
} ShSockSlot;

struct ShStateDelta {
    uint64_t     next_seq;
    ShSnapSlot  *snap_tab;
    uint32_t     snap_cap;
    uint32_t     snap_count;
    uint32_t     snap_tombs;
    ShSockSlot  *sock_tab;
    uint32_t     sock_cap;
    uint32_t     sock_count;
    uint32_t     sock_tombs;
    ShBufWriter  scratch_bw;   /* reusable patch serialization buffer */
    uint32_t    *scratch_gidx; /* reusable per-socket group index for batch fanout */
    uint32_t     scratch_gidx_cap;
    ShDeltaStats stats;
};

static void snap_obj_free(ShSnapObj *s) {
    if (!s) return;
    free(s->encoded);
    free(s->full_wire);
    snap_arena_destroy(&s->arena);
    for (uint32_t i = 0; i < s->trans_count; i++) {
        free(s->trans[i].wire);
    }
    free(s->trans);
    free(s);
}

static bool delta_rehash_snaps(ShStateDelta *e, uint32_t new_cap) {
    ShSnapSlot *nt = (ShSnapSlot *)calloc((size_t)new_cap, sizeof(ShSnapSlot));
    if (!nt) return false;
    uint32_t mask = new_cap - 1u;
    if (e->snap_tab) {
        for (uint32_t i = 0; i < e->snap_cap; i++) {
            if (e->snap_tab[i].state == 1u) {
                uint32_t h = (uint32_t)splitmix64(e->snap_tab[i].snap_id) & mask;
                while (nt[h].state == 1u) h = (h + 1u) & mask;
                nt[h] = e->snap_tab[i];
            }
        }
        free(e->snap_tab);
    }
    e->snap_tab = nt;
    e->snap_cap = new_cap;
    e->snap_tombs = 0u;
    return true;
}

static ShSnapSlot *delta_find_snap_slot(const ShStateDelta *e, uint64_t snap_id) {
    if (!e || !e->snap_tab || snap_id == 0u || e->snap_count == 0u) return NULL;
    uint32_t mask = e->snap_cap - 1u;
    uint32_t h = (uint32_t)splitmix64(snap_id) & mask;
    for (uint32_t p = 0; p < e->snap_cap; p++) {
        ShSnapSlot *s = &e->snap_tab[h];
        if (s->state == 0u) return NULL;
        if (s->state == 1u && s->snap_id == snap_id) return s;
        h = (h + 1u) & mask;
    }
    return NULL;
}

static ShSnapObj *delta_get_snap(const ShStateDelta *e, uint64_t snap_id) {
    ShSnapSlot *s = delta_find_snap_slot(e, snap_id);
    return s ? s->obj : NULL;
}

static bool delta_insert_snap(ShStateDelta *e, ShSnapObj *obj) {
    if ((e->snap_count + e->snap_tombs + 1u) * 4u > e->snap_cap * 3u) {
        uint32_t nc = (e->snap_count * 2u >= e->snap_cap) ? (e->snap_cap * 2u) : e->snap_cap;
        if (!delta_rehash_snaps(e, nc)) return false;
    }
    uint32_t mask = e->snap_cap - 1u;
    uint32_t h = (uint32_t)splitmix64(obj->snap_id) & mask;
    ShSnapSlot *tomb = NULL;
    for (;;) {
        ShSnapSlot *s = &e->snap_tab[h];
        if (s->state == 0u) {
            ShSnapSlot *dst = tomb ? tomb : s;
            if (dst->state == 2u) e->snap_tombs--;
            dst->snap_id = obj->snap_id;
            dst->obj = obj;
            dst->state = 1u;
            e->snap_count++;
            e->stats.active_snaps = e->snap_count;
            return true;
        }
        if (s->state == 2u && !tomb) tomb = s;
        h = (h + 1u) & mask;
    }
}

static void delta_decref_snap(ShStateDelta *e, uint64_t snap_id) {
    if (snap_id == 0u) return;
    ShSnapSlot *slot = delta_find_snap_slot(e, snap_id);
    if (!slot || !slot->obj) return;
    if (slot->obj->refcount > 1u) {
        slot->obj->refcount--;
        return;
    }
    ShSnapObj *obj = slot->obj;
    slot->obj = NULL;
    slot->snap_id = 0u;
    slot->state = 2u;
    e->snap_count--;
    e->snap_tombs++;
    e->stats.active_snaps = e->snap_count;
    snap_obj_free(obj);
}

static bool delta_rehash_socks(ShStateDelta *e, uint32_t new_cap) {
    ShSockSlot *nt = (ShSockSlot *)calloc((size_t)new_cap, sizeof(ShSockSlot));
    if (!nt) return false;
    uint32_t mask = new_cap - 1u;
    if (e->sock_tab) {
        for (uint32_t i = 0; i < e->sock_cap; i++) {
            if (e->sock_tab[i].state == 1u) {
                uint32_t h = (uint32_t)splitmix64((uint64_t)e->sock_tab[i].socket_id + 1u) & mask;
                while (nt[h].state == 1u) h = (h + 1u) & mask;
                nt[h] = e->sock_tab[i];
            }
        }
        free(e->sock_tab);
    }
    e->sock_tab = nt;
    e->sock_cap = new_cap;
    e->sock_tombs = 0u;
    return true;
}

static ShSockSlot *delta_find_sock(const ShStateDelta *e, uint32_t socket_id) {
    if (!e || !e->sock_tab || e->sock_count == 0u) return NULL;
    uint32_t mask = e->sock_cap - 1u;
    uint32_t h = (uint32_t)splitmix64((uint64_t)socket_id + 1u) & mask;
    for (uint32_t p = 0; p < e->sock_cap; p++) {
        ShSockSlot *s = &e->sock_tab[h];
        if (s->state == 0u) return NULL;
        if (s->state == 1u && s->socket_id == socket_id) return s;
        h = (h + 1u) & mask;
    }
    return NULL;
}

SH_API ShStateDelta *sh_delta_create(uint32_t initial_socket_cap) {
    ShStateDelta *e = (ShStateDelta *)calloc(1u, sizeof(ShStateDelta));
    if (!e) return NULL;
    uint32_t scap = next_pow2_u32(initial_socket_cap < 64u ? 64u : initial_socket_cap * 2u);
    if (!delta_rehash_socks(e, scap) || !delta_rehash_snaps(e, 256u)) {
        sh_delta_destroy(e);
        return NULL;
    }
    return e;
}

SH_API void sh_delta_destroy(ShStateDelta *eng) {
    if (!eng) return;
    if (eng->snap_tab) {
        for (uint32_t i = 0; i < eng->snap_cap; i++) {
            if (eng->snap_tab[i].state == 1u) {
                snap_obj_free(eng->snap_tab[i].obj);
            }
        }
        free(eng->snap_tab);
    }
    free(eng->sock_tab);
    free(eng->scratch_bw.buf);
    free(eng->scratch_gidx);
    free(eng);
}

SH_API ShDeltaStatus sh_delta_socket_enable(ShStateDelta *eng, uint32_t socket_id, bool enabled) {
    if (!eng) return SH_DELTA_ERR_ARGS;
    if (!enabled) {
        sh_delta_socket_remove(eng, socket_id);
        return SH_DELTA_OK;
    }
    if (delta_find_sock(eng, socket_id) != NULL) return SH_DELTA_OK;
    if ((eng->sock_count + eng->sock_tombs + 1u) * 4u > eng->sock_cap * 3u) {
        uint32_t nc = (eng->sock_count * 2u >= eng->sock_cap) ? (eng->sock_cap * 2u) : eng->sock_cap;
        if (!delta_rehash_socks(eng, nc)) return SH_DELTA_ERR_OOM;
    }
    uint32_t mask = eng->sock_cap - 1u;
    uint32_t h = (uint32_t)splitmix64((uint64_t)socket_id + 1u) & mask;
    ShSockSlot *tomb = NULL;
    for (;;) {
        ShSockSlot *s = &eng->sock_tab[h];
        if (s->state == 0u) {
            ShSockSlot *dst = tomb ? tomb : s;
            if (dst->state == 2u) eng->sock_tombs--;
            dst->socket_id = socket_id;
            dst->baseline[0] = 0u;
            dst->baseline[1] = 0u;
            dst->state = 1u;
            eng->sock_count++;
            return SH_DELTA_OK;
        }
        if (s->state == 2u && !tomb) tomb = s;
        h = (h + 1u) & mask;
    }
}

SH_API bool sh_delta_socket_enabled(const ShStateDelta *eng, uint32_t socket_id) {
    return delta_find_sock(eng, socket_id) != NULL;
}

SH_API void sh_delta_socket_reset(ShStateDelta *eng, uint32_t socket_id) {
    ShSockSlot *s = delta_find_sock(eng, socket_id);
    if (!s) return;
    for (int k = 0; k < SH_STATE_KIND_COUNT; k++) {
        if (s->baseline[k] != 0u) {
            delta_decref_snap(eng, s->baseline[k]);
            s->baseline[k] = 0u;
        }
    }
}

SH_API void sh_delta_socket_remove(ShStateDelta *eng, uint32_t socket_id) {
    ShSockSlot *s = delta_find_sock(eng, socket_id);
    if (!s) return;
    for (int k = 0; k < SH_STATE_KIND_COUNT; k++) {
        if (s->baseline[k] != 0u) {
            delta_decref_snap(eng, s->baseline[k]);
            s->baseline[k] = 0u;
        }
    }
    s->state = 2u;
    eng->sock_count--;
    eng->sock_tombs++;
}

SH_API uint64_t sh_delta_intern_snap(
    ShStateDelta *eng, ShStateKind kind, const uint8_t *utf8, size_t len)
{
    if (!eng || !utf8 || len == 0u || (unsigned)kind >= SH_STATE_KIND_COUNT) return 0u;
    ShSnapObj *obj = (ShSnapObj *)calloc(1u, sizeof(ShSnapObj));
    if (!obj) return 0u;

    obj->encoded = (uint8_t *)malloc(len);
    if (!obj->encoded) { free(obj); return 0u; }
    memcpy(obj->encoded, utf8, len);
    obj->encoded_len = len;

    bool oom = false;
    if (!snap_arena_parse(&obj->arena, obj->encoded, len, &oom)) {
        snap_obj_free(obj);
        return 0u;
    }
    const ShJsonNode *root = &obj->arena.nodes[obj->arena.root_idx];
    if (root->type != SH_JTYPE_OBJECT) {
        snap_obj_free(obj);
        return 0u;
    }

    /* Check terminal phases ("RESULT", "ENDED") for m.public (stateTransport.js line 19) */
    if (kind == SH_STATE_KIND_PUBLIC) {
        uint64_t ph_hash = hash_bytes64((const uint8_t *)"phase", 5u) ^ UINT64_C(0x535452494e470001);
        uint32_t ph_idx = jobj_find_key(&obj->arena, obj->encoded, root,
                                        (const uint8_t *)"phase", 5u, ph_hash);
        if (ph_idx != UINT32_MAX) {
            const ShJsonNode *phn = &obj->arena.nodes[ph_idx];
            if (phn->type == SH_JTYPE_STRING) {
                uint32_t plen = 0u;
                const uint8_t *ps = jnode_str_ptr(&obj->arena, obj->encoded, phn, &plen);
                if ((plen == 6u && memcmp(ps, "RESULT", 6u) == 0) ||
                    (plen == 5u && memcmp(ps, "ENDED", 5u) == 0)) {
                    obj->is_terminal = true;
                }
            }
        }
    }

    obj->kind = kind;
    obj->snap_id = ++eng->next_seq;
    obj->refcount = 1u;

    if (!delta_insert_snap(eng, obj)) {
        snap_obj_free(obj);
        return 0u;
    }
    return obj->snap_id;
}

SH_API void sh_delta_release_snap(ShStateDelta *eng, uint64_t snap_id) {
    if (!eng || snap_id == 0u) return;
    delta_decref_snap(eng, snap_id);
}

SH_API bool sh_delta_snap_is_terminal(const ShStateDelta *eng, uint64_t snap_id) {
    const ShSnapObj *s = delta_get_snap(eng, snap_id);
    return s ? s->is_terminal : false;
}

static bool snap_ensure_full_wire(ShSnapObj *snap) {
    if (snap->full_wire) return true;
    size_t klen = 0u;
    const char *kstr = state_kind_str(snap->kind, &klen);
    size_t seq_len = u64_dec_len(snap->snap_id);
    /* {"t":"m.state","kind":"<kind>","seq":<seq>,"full":<encoded>} */
    size_t total = 23u + klen + 8u + seq_len + 8u + snap->encoded_len + 1u;
    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) return false;
    size_t p = 0u;
    memcpy(buf + p, "{\"t\":\"m.state\",\"kind\":\"", 23u); p += 23u;
    memcpy(buf + p, kstr, klen); p += klen;
    memcpy(buf + p, "\",\"seq\":", 8u); p += 8u;
    p += write_u64_dec(buf + p, snap->snap_id);
    memcpy(buf + p, ",\"full\":", 8u); p += 8u;
    memcpy(buf + p, snap->encoded, snap->encoded_len); p += snap->encoded_len;
    buf[p++] = '}';
    snap->full_wire = buf;
    snap->full_wire_len = p;
    return true;
}

static ShTransition *snap_get_or_build_transition(
    ShStateDelta *eng, ShSnapObj *cur, uint64_t prev_snap_id, bool *out_oom)
{
    if (out_oom) *out_oom = false;
    for (uint32_t i = 0; i < cur->trans_count; i++) {
        if (cur->trans[i].prev_snap_id == prev_snap_id) {
            eng->stats.cache_hits++;
            return &cur->trans[i];
        }
    }
    eng->stats.cache_misses++;

    if (cur->trans_count >= cur->trans_cap) {
        uint32_t nc = (cur->trans_cap == 0u) ? 4u : cur->trans_cap * 2u;
        ShTransition *nt = (ShTransition *)realloc(cur->trans, (size_t)nc * sizeof(ShTransition));
        if (!nt) {
            if (out_oom) *out_oom = true;
            return NULL;
        }
        cur->trans = nt;
        cur->trans_cap = nc;
    }

    ShTransition *tr = &cur->trans[cur->trans_count];
    tr->prev_snap_id = prev_snap_id;
    tr->wire = NULL;
    tr->wire_len = 0u;

    ShSnapObj *prev = delta_get_snap(eng, prev_snap_id);
    if (prev && prev != cur && prev->kind == cur->kind) {
        eng->scratch_bw.len = 0u;
        eng->scratch_bw.fixed = false;
        eng->scratch_bw.overflow = false;

        size_t klen = 0u;
        const char *kstr = state_kind_str(cur->kind, &klen);
        /* {"t":"m.state","kind":"<kind>","seq":<seq>,"base":<base>,"patch": */
        bw_put_bytes(&eng->scratch_bw, (const uint8_t *)"{\"t\":\"m.state\",\"kind\":\"", 23u);
        bw_put_bytes(&eng->scratch_bw, (const uint8_t *)kstr, klen);
        bw_put_bytes(&eng->scratch_bw, (const uint8_t *)"\",\"seq\":", 8u);
        bw_put_u64(&eng->scratch_bw, cur->snap_id);
        bw_put_bytes(&eng->scratch_bw, (const uint8_t *)",\"base\":", 8u);
        bw_put_u64(&eng->scratch_bw, prev->snap_id);
        bw_put_bytes(&eng->scratch_bw, (const uint8_t *)",\"patch\":", 9u);

        ShDeltaStatus st = diff_arenas(
            &prev->arena, prev->encoded,
            &cur->arena, cur->encoded,
            &eng->scratch_bw);
        bw_put_byte(&eng->scratch_bw, '}');

        if (eng->scratch_bw.overflow) {
            if (out_oom) *out_oom = true;
            return NULL;
        }

        /* Exact FULL_OVERHEAD = 64 byte rule (server/stateTransport.js line 71) */
        if (st == SH_DELTA_OK && eng->scratch_bw.len < cur->encoded_len + SH_DELTA_FULL_OVERHEAD) {
            uint8_t *copy = (uint8_t *)malloc(eng->scratch_bw.len);
            if (!copy) {
                if (out_oom) *out_oom = true;
                return NULL;
            }
            memcpy(copy, eng->scratch_bw.buf, eng->scratch_bw.len);
            tr->wire = copy;
            tr->wire_len = eng->scratch_bw.len;
        }
    }

    cur->trans_count++;
    return tr;
}

SH_API ShDeltaStatus sh_delta_prepare_batch(
    ShStateDelta *eng,
    ShStateKind kind,
    uint64_t snap_id,
    const uint32_t *socket_ids,
    uint32_t socket_count,
    ShDeltaGroup *out_groups,
    uint32_t max_groups,
    uint32_t *out_group_count,
    uint32_t *scratch_sock_buf)
{
    if (!eng || !out_groups || !out_group_count || (unsigned)kind >= SH_STATE_KIND_COUNT) {
        return SH_DELTA_ERR_ARGS;
    }
    *out_group_count = 0u;
    if (socket_count == 0u) return SH_DELTA_OK;
    if (!socket_ids || !scratch_sock_buf || max_groups == 0u) return SH_DELTA_ERR_ARGS;

    ShSnapObj *cur = delta_get_snap(eng, snap_id);
    if (!cur || cur->kind != kind) return SH_DELTA_ERR_NOT_FOUND;

    /* Terminal m.public stays plain for every socket (stateTransport.js line 50) */
    if (cur->is_terminal) {
        memcpy(scratch_sock_buf, socket_ids, (size_t)socket_count * sizeof(uint32_t));
        out_groups[0] = (ShDeltaGroup){
            .wire_ptr     = cur->encoded,
            .wire_len     = cur->encoded_len,
            .is_delta     = false,
            .is_plain     = true,
            .prev_snap_id = UINT64_MAX,
            .socket_ids   = scratch_sock_buf,
            .socket_count = socket_count
        };
        *out_group_count = 1u;
        return SH_DELTA_OK;
    }

    if (socket_count > eng->scratch_gidx_cap) {
        uint32_t nc = next_pow2_u32(socket_count < 64u ? 64u : socket_count);
        uint32_t *p = (uint32_t *)realloc(eng->scratch_gidx, (size_t)nc * sizeof(uint32_t));
        if (!p) return SH_DELTA_ERR_OOM;
        eng->scratch_gidx = p;
        eng->scratch_gidx_cap = nc;
    }

    /* Group sockets by their baseline prev_snap_id (UINT64_MAX = plain, 0 = full) */
    uint32_t gcount = 0u;
    for (uint32_t i = 0; i < socket_count; i++) {
        uint32_t sid = socket_ids[i];
        const ShSockSlot *sock = delta_find_sock(eng, sid);
        uint64_t key = UINT64_MAX;
        if (sock) {
            uint64_t prev_id = sock->baseline[kind];
            key = (prev_id == 0u || prev_id == snap_id) ? 0u : prev_id;
        }
        uint32_t gi = UINT32_MAX;
        for (uint32_t g = 0; g < gcount; g++) {
            if (out_groups[g].prev_snap_id == key) {
                gi = g;
                break;
            }
        }
        if (gi == UINT32_MAX) {
            if (gcount >= max_groups) return SH_DELTA_ERR_BUF_SMALL;
            gi = gcount++;
            out_groups[gi] = (ShDeltaGroup){
                .wire_ptr     = NULL,
                .wire_len     = 0u,
                .is_delta     = false,
                .is_plain     = (key == UINT64_MAX),
                .prev_snap_id = key,
                .socket_ids   = NULL,
                .socket_count = 0u
            };
        }
        out_groups[gi].socket_count++;
        eng->scratch_gidx[i] = gi;
    }

    /* Assign contiguous slices inside scratch_sock_buf and scatter socket_ids */
    uint32_t offset = 0u;
    for (uint32_t g = 0; g < gcount; g++) {
        out_groups[g].socket_ids = scratch_sock_buf + offset;
        offset += out_groups[g].socket_count;
        out_groups[g].socket_count = 0u; /* reset to act as write cursor */
    }
    for (uint32_t i = 0; i < socket_count; i++) {
        uint32_t gi = eng->scratch_gidx[i];
        out_groups[gi].socket_ids[out_groups[gi].socket_count++] = socket_ids[i];
    }

    /* Resolve wire buffer ONCE per unique baseline group */
    for (uint32_t g = 0; g < gcount; g++) {
        ShDeltaGroup *grp = &out_groups[g];
        if (grp->is_plain) {
            grp->wire_ptr = cur->encoded;
            grp->wire_len = cur->encoded_len;
            grp->is_delta = false;
            continue;
        }
        if (grp->prev_snap_id == 0u) {
            if (!snap_ensure_full_wire(cur)) return SH_DELTA_ERR_OOM;
            grp->wire_ptr = cur->full_wire;
            grp->wire_len = cur->full_wire_len;
            grp->is_delta = false;
            continue;
        }
        bool oom = false;
        ShTransition *tr = snap_get_or_build_transition(eng, cur, grp->prev_snap_id, &oom);
        if (oom || !tr) return SH_DELTA_ERR_OOM;
        if (tr->wire) {
            grp->wire_ptr = tr->wire;
            grp->wire_len = tr->wire_len;
            grp->is_delta = true;
        } else {
            if (!snap_ensure_full_wire(cur)) return SH_DELTA_ERR_OOM;
            grp->wire_ptr = cur->full_wire;
            grp->wire_len = cur->full_wire_len;
            grp->is_delta = false;
        }
    }

    *out_group_count = gcount;
    return SH_DELTA_OK;
}

SH_API ShDeltaStatus sh_delta_commit(
    ShStateDelta *eng, uint32_t socket_id, ShStateKind kind, uint64_t snap_id)
{
    if (!eng || (unsigned)kind >= SH_STATE_KIND_COUNT) return SH_DELTA_ERR_ARGS;
    ShSnapObj *cur = delta_get_snap(eng, snap_id);
    if (!cur || cur->kind != kind) return SH_DELTA_ERR_NOT_FOUND;
    if (cur->is_terminal) return SH_DELTA_OK; /* terminal frames do not alter baseline */

    ShSockSlot *sock = delta_find_sock(eng, socket_id);
    if (!sock) return SH_DELTA_OK;

    uint64_t old_id = sock->baseline[kind];
    if (old_id != snap_id) {
        /* Determine whether a delta transition was cached for stats accounting */
        bool used_delta = false;
        size_t delta_bytes = 0u;
        if (old_id != 0u) {
            for (uint32_t i = 0; i < cur->trans_count; i++) {
                if (cur->trans[i].prev_snap_id == old_id && cur->trans[i].wire != NULL) {
                    used_delta = true;
                    delta_bytes = cur->trans[i].wire_len;
                    break;
                }
            }
        }
        cur->refcount++;
        sock->baseline[kind] = snap_id;
        if (old_id != 0u) {
            delta_decref_snap(eng, old_id);
        }
        if (used_delta) {
            eng->stats.delta_frames++;
            eng->stats.delta_bytes += (uint64_t)delta_bytes;
            eng->stats.plain_bytes_avoided += (uint64_t)cur->encoded_len;
        } else {
            eng->stats.full_frames++;
            eng->stats.full_bytes += (uint64_t)cur->encoded_len;
        }
    } else {
        eng->stats.full_frames++;
        eng->stats.full_bytes += (uint64_t)cur->encoded_len;
    }
    return SH_DELTA_OK;
}

SH_API ShDeltaStatus sh_delta_commit_group(
    ShStateDelta *eng, ShStateKind kind, uint64_t snap_id, const ShDeltaGroup *group)
{
    if (!eng || !group || (unsigned)kind >= SH_STATE_KIND_COUNT) return SH_DELTA_ERR_ARGS;
    if (group->is_plain || group->socket_count == 0u) return SH_DELTA_OK;
    ShSnapObj *cur = delta_get_snap(eng, snap_id);
    if (!cur || cur->kind != kind) return SH_DELTA_ERR_NOT_FOUND;
    if (cur->is_terminal) return SH_DELTA_OK;

    for (uint32_t i = 0; i < group->socket_count; i++) {
        ShSockSlot *sock = delta_find_sock(eng, group->socket_ids[i]);
        if (!sock) continue;
        uint64_t old_id = sock->baseline[kind];
        if (old_id != snap_id) {
            cur->refcount++;
            sock->baseline[kind] = snap_id;
            if (old_id != 0u) {
                delta_decref_snap(eng, old_id);
            }
        }
        if (group->is_delta) {
            eng->stats.delta_frames++;
            eng->stats.delta_bytes += (uint64_t)group->wire_len;
            eng->stats.plain_bytes_avoided += (uint64_t)cur->encoded_len;
        } else {
            eng->stats.full_frames++;
            eng->stats.full_bytes += (uint64_t)cur->encoded_len;
        }
    }
    return SH_DELTA_OK;
}

SH_API void sh_delta_get_stats(const ShStateDelta *eng, ShDeltaStats *out_stats) {
    if (!out_stats) return;
    if (!eng) {
        memset(out_stats, 0, sizeof(*out_stats));
        return;
    }
    *out_stats = eng->stats;
}

/* =========================================================================
 * D. Zero-Copy Cluster Link Binary Codec, Frame Inspector & Rate Limiters
 * ========================================================================= */

static inline bool link_conn_id_ok(uint32_t conn_id) {
    return conn_id >= 1u && conn_id <= SH_LINK_MAX_CONN_ID;
}

SH_API size_t sh_link_encode_open(
    uint8_t *out, size_t out_cap, uint32_t conn_id,
    const char *ip, const char *origin, const char *proto, const char *id)
{
    if (!out || !link_conn_id_ok(conn_id) || !ip || !origin || !proto) return 0u;
    if (out_cap < SH_LINK_HEADER_LEN + 32u) return 0u;

    out[0] = (uint8_t)SH_LINK_OP_OPEN;
    write_be32(out + 1u, conn_id);

    ShBufWriter bw = {
        .buf = out + SH_LINK_HEADER_LEN,
        .len = 0u,
        .cap = out_cap - SH_LINK_HEADER_LEN,
        .fixed = true,
        .overflow = false
    };
    bw_put_bytes(&bw, (const uint8_t *)"{\"ip\":", 6u);
    bw_put_json_string(&bw, (const uint8_t *)ip, strlen(ip));
    bw_put_bytes(&bw, (const uint8_t *)",\"origin\":", 10u);
    bw_put_json_string(&bw, (const uint8_t *)origin, strlen(origin));
    bw_put_bytes(&bw, (const uint8_t *)",\"proto\":", 9u);
    bw_put_json_string(&bw, (const uint8_t *)proto, strlen(proto));
    if (id && id[0] != '\0') {
        bw_put_bytes(&bw, (const uint8_t *)",\"id\":", 6u);
        bw_put_json_string(&bw, (const uint8_t *)id, strlen(id));
    }
    bw_put_byte(&bw, '}');
    if (bw.overflow || bw.len > 1024u) return 0u;
    return SH_LINK_HEADER_LEN + bw.len;
}

SH_API size_t sh_link_encode_data(
    uint8_t *out, size_t out_cap, uint32_t conn_id,
    const uint8_t *data, size_t data_len)
{
    if (!out || !link_conn_id_ok(conn_id) || !data || data_len == 0u) return 0u;
    if (data_len > SH_LINK_MAX_FRAME - SH_LINK_HEADER_LEN) return 0u;
    size_t total = SH_LINK_HEADER_LEN + data_len;
    if (total > out_cap) return 0u;
    out[0] = (uint8_t)SH_LINK_OP_DATA;
    write_be32(out + 1u, conn_id);
    memcpy(out + SH_LINK_HEADER_LEN, data, data_len);
    return total;
}

SH_API size_t sh_link_encode_close(
    uint8_t *out, size_t out_cap, uint32_t conn_id,
    uint16_t code, const uint8_t *reason, size_t reason_len)
{
    if (!out || !link_conn_id_ok(conn_id)) return 0u;
    if (!reason) reason_len = 0u;
    if (reason_len > SH_LINK_MAX_CLOSE_REASON) reason_len = SH_LINK_MAX_CLOSE_REASON;
    size_t total = SH_LINK_HEADER_LEN + 2u + reason_len;
    if (total > out_cap) return 0u;
    uint16_t eff_code = (code >= 1000u && code <= 4999u) ? code : (uint16_t)SH_LINK_ABNORMAL_CODE;
    out[0] = (uint8_t)SH_LINK_OP_CLOSE;
    write_be32(out + 1u, conn_id);
    write_be16(out + SH_LINK_HEADER_LEN, eff_code);
    if (reason_len > 0u) {
        memcpy(out + SH_LINK_HEADER_LEN + 2u, reason, reason_len);
    }
    return total;
}

SH_API size_t sh_link_encode_fanout(
    uint8_t *out, size_t out_cap,
    const ShLinkFanoutTarget *targets, uint32_t target_count,
    const uint8_t *shared, size_t shared_len)
{
    if (!out || !targets || target_count < 1u || target_count > SH_LINK_MAX_FANOUT_TARGETS) {
        return 0u;
    }
    if (!shared && shared_len > 0u) return 0u;

    size_t table_bytes = (size_t)target_count * 12u;
    size_t total = SH_LINK_HEADER_LEN + table_bytes;
    for (uint32_t i = 0; i < target_count; i++) {
        if (!link_conn_id_ok(targets[i].conn_id)) return 0u;
        if (targets[i].prefix_len > 0u && !targets[i].prefix_ptr) return 0u;
        if (targets[i].suffix_len > 0u && !targets[i].suffix_ptr) return 0u;
        size_t add = (size_t)targets[i].prefix_len + (size_t)targets[i].suffix_len;
        if (add > SH_LINK_MAX_FRAME || total + add > SH_LINK_MAX_FRAME) return 0u;
        total += add;
    }
    if (shared_len > SH_LINK_MAX_FRAME || total + shared_len > SH_LINK_MAX_FRAME) return 0u;
    total += shared_len;
    if (total > out_cap) return 0u;

    out[0] = (uint8_t)SH_LINK_OP_FANOUT;
    write_be32(out + 1u, target_count);

    uint8_t *tab = out + SH_LINK_HEADER_LEN;
    uint8_t *body = tab + table_bytes;
    for (uint32_t i = 0; i < target_count; i++) {
        write_be32(tab + (size_t)i * 12u,      targets[i].conn_id);
        write_be32(tab + (size_t)i * 12u + 4u, targets[i].prefix_len);
        write_be32(tab + (size_t)i * 12u + 8u, targets[i].suffix_len);
        if (targets[i].prefix_len > 0u) {
            memcpy(body, targets[i].prefix_ptr, targets[i].prefix_len);
            body += targets[i].prefix_len;
        }
        if (targets[i].suffix_len > 0u) {
            memcpy(body, targets[i].suffix_ptr, targets[i].suffix_len);
            body += targets[i].suffix_len;
        }
    }
    if (shared_len > 0u) {
        memcpy(body, shared, shared_len);
    }
    return total;
}

static bool link_id_char_ok(uint8_t c) {
    return (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') ||
           c == '_' || c == '.' || c == '-';
}

/* Validates OPEN JSON strictly matching server/cluster/link.js lines 107-115 */
static bool link_validate_open_json(const uint8_t *p, size_t n, ShLinkDecoded *out) {
    size_t i = json_skip_ws(p, n, 0u);
    if (i >= n || p[i] != (uint8_t)'{') return false;
    i = json_skip_ws(p, n, i + 1u);

    bool has_ip = false, has_origin = false, has_proto = false, has_id = false;
    uint32_t key_count = 0u;

    while (i < n) {
        if (p[i] != (uint8_t)'"') return false;
        size_t ks = i + 1u;
        size_t ke = json_skip_string(p, n, i);
        if (ke == SIZE_MAX) return false;
        size_t klen = (ke - 1u) - ks;

        i = json_skip_ws(p, n, ke);
        if (i >= n || p[i] != (uint8_t)':') return false;
        i = json_skip_ws(p, n, i + 1u);
        if (i >= n || p[i] != (uint8_t)'"') return false;

        size_t vs = i + 1u;
        size_t ve = json_skip_string(p, n, i);
        if (ve == SIZE_MAX) return false;
        size_t vlen = (ve - 1u) - vs;

        if (klen == 2u && memcmp(p + ks, "ip", 2u) == 0) {
            if (has_ip || vlen < 1u || vlen > 64u) return false;
            has_ip = true;
            out->open_ip_ptr = p + vs;
            out->open_ip_len = vlen;
        } else if (klen == 6u && memcmp(p + ks, "origin", 6u) == 0) {
            if (has_origin || vlen > 512u) return false;
            has_origin = true;
            out->open_origin_ptr = p + vs;
            out->open_origin_len = vlen;
        } else if (klen == 5u && memcmp(p + ks, "proto", 5u) == 0) {
            if (has_proto) return false;
            bool ok_proto = (vlen == 4u && memcmp(p + vs, "http", 4u) == 0) ||
                            (vlen == 5u && memcmp(p + vs, "https", 5u) == 0);
            if (!ok_proto) return false;
            has_proto = true;
            out->open_proto_ptr = p + vs;
            out->open_proto_len = vlen;
        } else if (klen == 2u && memcmp(p + ks, "id", 2u) == 0) {
            if (has_id || vlen < 1u || vlen > 256u) return false;
            for (size_t j = 0; j < vlen; j++) {
                if (!link_id_char_ok(p[vs + j])) return false;
            }
            has_id = true;
            out->open_has_id = true;
            out->open_id_ptr = p + vs;
            out->open_id_len = vlen;
        } else {
            return false; /* unexpected key */
        }

        key_count++;
        i = json_skip_ws(p, n, ve);
        if (i >= n) return false;
        if (p[i] == (uint8_t)'}') {
            i = json_skip_ws(p, n, i + 1u);
            if (i != n) return false;
            return has_ip && has_origin && has_proto && (key_count == (has_id ? 4u : 3u));
        }
        if (p[i] != (uint8_t)',') return false;
        i = json_skip_ws(p, n, i + 1u);
    }
    return false;
}

SH_API ShLinkStatus sh_link_decode(
    const uint8_t *in, size_t in_len, ShLinkSender from,
    ShLinkDecoded *out,
    ShLinkFanoutTarget *targets_buf, uint32_t max_targets)
{
    if (!out) return SH_LINK_ERR_BAD_FRAME;
    memset(out, 0, sizeof(*out));
    if (!in || in_len < SH_LINK_HEADER_LEN || in_len > SH_LINK_MAX_FRAME) {
        return SH_LINK_ERR_BAD_FRAME;
    }

    uint8_t op = in[0];
    uint32_t n = read_be32(in + 1u);
    const uint8_t *payload = in + SH_LINK_HEADER_LEN;
    size_t payload_len = in_len - SH_LINK_HEADER_LEN;

    if (op == SH_LINK_OP_FANOUT) {
        if (from != SH_LINK_FROM_COORDINATOR || n < 1u || n > SH_LINK_MAX_FANOUT_TARGETS) {
            return SH_LINK_ERR_BAD_FANOUT;
        }
        size_t table_bytes = (size_t)n * 12u;
        if (payload_len < table_bytes) return SH_LINK_ERR_BAD_FANOUT;
        if (!targets_buf || max_targets < n) return SH_LINK_ERR_BUF_SMALL;

        /* Stack-allocated open-addressed duplicate connId detector (size <= 8192) */
        uint32_t seen_buf[8192];
        uint32_t seen_cap = next_pow2_u32(n < 8u ? 16u : n * 2u);
        uint32_t seen_mask = seen_cap - 1u;
        memset(seen_buf, 0, (size_t)seen_cap * sizeof(uint32_t));

        size_t offset = table_bytes;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t cid = read_be32(payload + (size_t)i * 12u);
            uint32_t plen = read_be32(payload + (size_t)i * 12u + 4u);
            uint32_t slen = read_be32(payload + (size_t)i * 12u + 8u);
            if (!link_conn_id_ok(cid)) return SH_LINK_ERR_BAD_FANOUT;

            /* Duplicate check */
            uint32_t h = (uint32_t)splitmix64(cid) & seen_mask;
            while (seen_buf[h] != 0u) {
                if (seen_buf[h] == cid) return SH_LINK_ERR_BAD_FANOUT;
                h = (h + 1u) & seen_mask;
            }
            seen_buf[h] = cid;

            if ((uint64_t)plen + (uint64_t)slen > (uint64_t)(payload_len - offset)) {
                return SH_LINK_ERR_BAD_FANOUT;
            }
            const uint8_t *pptr = payload + offset;
            if (plen > 0u && !sh_utf8_valid(pptr, plen)) return SH_LINK_ERR_BAD_UTF8;
            offset += plen;
            const uint8_t *sptr = payload + offset;
            if (slen > 0u && !sh_utf8_valid(sptr, slen)) return SH_LINK_ERR_BAD_UTF8;
            offset += slen;

            targets_buf[i] = (ShLinkFanoutTarget){
                .conn_id    = cid,
                .prefix_ptr = pptr,
                .prefix_len = plen,
                .suffix_ptr = sptr,
                .suffix_len = slen
            };
        }

        const uint8_t *shared_ptr = payload + offset;
        size_t shared_len = payload_len - offset;
        if (shared_len > 0u && !sh_utf8_valid(shared_ptr, shared_len)) {
            return SH_LINK_ERR_BAD_UTF8;
        }

        out->op = op;
        out->target_count = n;
        out->data_ptr = shared_ptr;
        out->data_len = shared_len;
        return SH_LINK_OK;
    }

    if (!link_conn_id_ok(n)) return SH_LINK_ERR_BAD_CONN;

    if (op == SH_LINK_OP_OPEN) {
        if (from != SH_LINK_FROM_INGRESS || payload_len > 1024u || !sh_utf8_valid(payload, payload_len)) {
            return SH_LINK_ERR_BAD_OPEN;
        }
        if (!link_validate_open_json(payload, payload_len, out)) {
            return SH_LINK_ERR_BAD_OPEN;
        }
        out->op = op;
        out->conn_id = n;
        out->data_ptr = payload;
        out->data_len = payload_len;
        return SH_LINK_OK;
    }

    if (op == SH_LINK_OP_DATA) {
        size_t max_len = (from == SH_LINK_FROM_INGRESS) ? SH_LINK_MAX_CLIENT_TEXT : SH_LINK_MAX_FRAME;
        if (payload_len == 0u || payload_len > max_len || !sh_utf8_valid(payload, payload_len)) {
            return SH_LINK_ERR_BAD_DATA;
        }
        out->op = op;
        out->conn_id = n;
        out->data_ptr = payload;
        out->data_len = payload_len;
        return SH_LINK_OK;
    }

    if (op == SH_LINK_OP_CLOSE) {
        if (payload_len < 2u || payload_len > 2u + SH_LINK_MAX_CLOSE_REASON) {
            return SH_LINK_ERR_BAD_CLOSE;
        }
        uint16_t code = read_be16(payload);
        if (code < 1000u || code > 4999u) return SH_LINK_ERR_BAD_CLOSE;
        const uint8_t *rptr = payload + 2u;
        size_t rlen = payload_len - 2u;
        if (rlen > 0u && !sh_utf8_valid(rptr, rlen)) return SH_LINK_ERR_BAD_CLOSE;
        out->op = op;
        out->conn_id = n;
        out->close_code = code;
        out->data_ptr = rptr;
        out->data_len = rlen;
        return SH_LINK_OK;
    }

    return SH_LINK_ERR_UNKNOWN_OP;
}

/* ---- Single-Pass Zero-Alloc JSON Frame Inspector ---- */

SH_API bool sh_net_is_compressible_type(const uint8_t *type, size_t len) {
    if (!type || len < 4u || len > 11u) return false;
    /* Exact wsCompression.js COMPRESSIBLE allowlist (11 types):
     * m.public, m.private, m.state, m.unitStats, m.field, m.damage,
     * b.damage, b.start, b.snap, b.ev, b.ext */
    if (type[0] == (uint8_t)'m' && type[1] == (uint8_t)'.') {
        switch (len) {
            case 7u:
                return memcmp(type + 2u, "state", 5u) == 0 ||
                       memcmp(type + 2u, "field", 5u) == 0;
            case 8u:
                return memcmp(type + 2u, "public", 6u) == 0 ||
                       memcmp(type + 2u, "damage", 6u) == 0;
            case 9u:
                return memcmp(type + 2u, "private", 7u) == 0;
            case 11u:
                return memcmp(type + 2u, "unitStats", 9u) == 0;
            default:
                return false;
        }
    }
    if (type[0] == (uint8_t)'b' && type[1] == (uint8_t)'.') {
        switch (len) {
            case 4u: return memcmp(type + 2u, "ev",     2u) == 0;
            case 5u: return memcmp(type + 2u, "ext",    3u) == 0;
            case 6u: return memcmp(type + 2u, "snap",   4u) == 0;
            case 7u: return memcmp(type + 2u, "start",  5u) == 0;
            case 8u: return memcmp(type + 2u, "damage", 6u) == 0;
            default: return false;
        }
    }
    return false;
}

SH_API bool sh_net_is_heavy_type(const uint8_t *type, size_t len) {
    if (!type || len < 7u || len > 19u) return false;
    /* Exact server/net.js HEAVY_TYPES allowlist (17 types):
     * g.watch, room.loadout, room.ownership, room.diy, room.elo, room.trophies,
     * rc.verify, room.skins, room.card, queue.join, room.list, room.spectate,
     * room.setPlugins, plugins.preview, room.rerollSetup, room.proposeVersion,
     * state.resync */
    switch (len) {
        case 7u:
            return memcmp(type, "g.watch", 7u) == 0;
        case 8u:
            return memcmp(type, "room.diy", 8u) == 0 ||
                   memcmp(type, "room.elo", 8u) == 0;
        case 9u:
            return memcmp(type, "rc.verify", 9u) == 0 ||
                   memcmp(type, "room.card", 9u) == 0 ||
                   memcmp(type, "room.list", 9u) == 0;
        case 10u:
            return memcmp(type, "room.skins", 10u) == 0 ||
                   memcmp(type, "queue.join", 10u) == 0;
        case 12u:
            return memcmp(type, "room.loadout", 12u) == 0 ||
                   memcmp(type, "state.resync", 12u) == 0;
        case 13u:
            return memcmp(type, "room.trophies", 13u) == 0 ||
                   memcmp(type, "room.spectate", 13u) == 0;
        case 14u:
            return memcmp(type, "room.ownership", 14u) == 0;
        case 15u:
            return memcmp(type, "room.setPlugins", 15u) == 0 ||
                   memcmp(type, "plugins.preview", 15u) == 0;
        case 16u:
            return memcmp(type, "room.rerollSetup", 16u) == 0;
        case 19u:
            return memcmp(type, "room.proposeVersion", 19u) == 0;
        default:
            return false;
    }
}

static bool parse_i64_exact(const uint8_t *p, size_t n, int64_t *out) {
    if (n == 0u || n > 19u) return false;
    size_t i = 0u;
    bool neg = false;
    if (p[0] == (uint8_t)'-') {
        neg = true;
        i = 1u;
        if (n == 1u) return false;
    }
    if (p[i] == (uint8_t)'0' && i + 1u < n) return false;
    uint64_t v = 0u;
    for (; i < n; i++) {
        if (p[i] < (uint8_t)'0' || p[i] > (uint8_t)'9') return false;
        v = v * 10u + (uint64_t)(p[i] - (uint8_t)'0');
    }
    *out = neg ? -(int64_t)v : (int64_t)v;
    return true;
}

SH_API void sh_net_inspect_frame(const uint8_t *buf, size_t len, ShFrameInspect *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!buf || len == 0u) return;

    out->valid_utf8 = sh_utf8_valid(buf, len);
    if (!out->valid_utf8) return;

    size_t i = json_skip_ws(buf, len, 0u);
    if (i >= len || buf[i] != (uint8_t)'{') return;
    i = json_skip_ws(buf, len, i + 1u);
    if (i < len && buf[i] == (uint8_t)'}') {
        i = json_skip_ws(buf, len, i + 1u);
        out->valid_object = (i == len);
        return;
    }

    while (i < len) {
        if (buf[i] != (uint8_t)'"') return;
        size_t ks = i + 1u;
        size_t ke = json_skip_string(buf, len, i);
        if (ke == SIZE_MAX) return;
        size_t klen = (ke - 1u) - ks;

        i = json_skip_ws(buf, len, ke);
        if (i >= len || buf[i] != (uint8_t)':') return;
        i = json_skip_ws(buf, len, i + 1u);
        if (i >= len) return;

        size_t vs = i;
        size_t ve = json_skip_value(buf, len, i);
        if (ve == SIZE_MAX) return;

        if (klen == 1u && buf[ks] == (uint8_t)'t') {
            if (buf[vs] == (uint8_t)'"' && ve >= vs + 2u) {
                out->has_type = true;
                out->type_ptr = buf + vs + 1u;
                out->type_len = (ve - vs) - 2u;
            }
        } else if (klen == 3u && memcmp(buf + ks, "rid", 3u) == 0) {
            out->has_rid = true;
            out->rid_raw_ptr = buf + vs;
            out->rid_raw_len = ve - vs;
            int64_t rval = 0;
            if (parse_i64_exact(buf + vs, ve - vs, &rval)) {
                out->rid_is_int = true;
                out->rid_int = rval;
            } else {
                out->rid_is_int = false;
                out->rid_int = 0;
            }
        } else if (klen == 5u && memcmp(buf + ks, "phase", 5u) == 0) {
            if (buf[vs] == (uint8_t)'"' && ve >= vs + 2u) {
                out->has_phase = true;
                out->phase_ptr = buf + vs + 1u;
                out->phase_len = (ve - vs) - 2u;
            }
        }

        i = json_skip_ws(buf, len, ve);
        if (i >= len) return;
        if (buf[i] == (uint8_t)'}') {
            i = json_skip_ws(buf, len, i + 1u);
            if (i != len) return;
            out->valid_object = true;
            break;
        }
        if (buf[i] != (uint8_t)',') return;
        i = json_skip_ws(buf, len, i + 1u);
    }

    if (out->valid_object && out->has_type) {
        out->is_compressible = sh_net_is_compressible_type(out->type_ptr, out->type_len);
        out->is_heavy = sh_net_is_heavy_type(out->type_ptr, out->type_len);
        bool is_pub = (out->type_len == 8u && memcmp(out->type_ptr, "m.public", 8u) == 0);
        bool is_priv = (out->type_len == 9u && memcmp(out->type_ptr, "m.private", 9u) == 0);
        out->is_state_kind = is_pub || is_priv;
        if (is_pub && out->has_phase) {
            out->is_terminal_public =
                (out->phase_len == 6u && memcmp(out->phase_ptr, "RESULT", 6u) == 0) ||
                (out->phase_len == 5u && memcmp(out->phase_ptr, "ENDED", 5u) == 0);
        }
    }
}

/* ---- Compact 32-Byte Dual Token Bucket Rate Limiter ---- */

static inline uint16_t rl_clamp_burst_milli(uint16_t burst) {
    uint32_t m = (uint32_t)burst * 1000u;
    return (m > 65000u) ? 65000u : (uint16_t)m;
}

SH_API void sh_ratelimit_init(
    ShConnRateLimit *rl, uint64_t now_ms, const ShRateLimitConfig *cfg)
{
    if (!rl) return;
    uint16_t gen_burst = cfg ? cfg->rate_burst : (uint16_t)SH_NET_RATE_BURST;
    uint16_t hvy_burst = cfg ? cfg->heavy_burst : (uint16_t)SH_NET_HEAVY_BURST;
    rl->gen_last_ms = now_ms;
    rl->heavy_last_ms = now_ms;
    rl->drop_window_ms = now_ms;
    rl->gen_tokens_milli = rl_clamp_burst_milli(gen_burst);
    rl->heavy_tokens_milli = rl_clamp_burst_milli(hvy_burst);
    rl->drops = 0u;
    rl->flags = 0u;
}

static inline bool rl_bucket_take(
    uint64_t *last_ms, uint16_t *tokens_milli,
    uint64_t now_ms, uint16_t rate_per_sec, uint16_t burst)
{
    uint32_t cap_milli = rl_clamp_burst_milli(burst);
    uint64_t dt = (now_ms > *last_ms) ? (now_ms - *last_ms) : 0u;
    *last_ms = now_ms;
    uint32_t cur = *tokens_milli;
    if (dt >= 65536u || (rate_per_sec > 0u && dt * (uint64_t)rate_per_sec >= cap_milli)) {
        cur = cap_milli;
    } else {
        uint32_t add = (uint32_t)(dt * (uint64_t)rate_per_sec);
        cur = (cur + add > cap_milli) ? cap_milli : (cur + add);
    }
    if (cur >= 1000u) {
        *tokens_milli = (uint16_t)(cur - 1000u);
        return true;
    }
    *tokens_milli = (uint16_t)cur;
    return false;
}

SH_API ShRateLimitResult sh_ratelimit_take(
    ShConnRateLimit *rl, uint64_t now_ms, bool is_heavy, const ShRateLimitConfig *cfg)
{
    if (!rl) return SH_RL_CLOSE_ABUSE;
    uint16_t gen_rate   = cfg ? cfg->rate_per_sec        : (uint16_t)SH_NET_RATE_PER_SEC;
    uint16_t gen_burst  = cfg ? cfg->rate_burst          : (uint16_t)SH_NET_RATE_BURST;
    uint16_t abuse_lim  = cfg ? cfg->abuse_drops_per_sec : (uint16_t)SH_NET_ABUSE_DROPS_PER_SEC;
    uint16_t hvy_rate   = cfg ? cfg->heavy_per_sec       : (uint16_t)SH_NET_HEAVY_PER_SEC;
    uint16_t hvy_burst  = cfg ? cfg->heavy_burst         : (uint16_t)SH_NET_HEAVY_BURST;

    if (!rl_bucket_take(&rl->gen_last_ms, &rl->gen_tokens_milli, now_ms, gen_rate, gen_burst)) {
        if (now_ms >= rl->drop_window_ms && (now_ms - rl->drop_window_ms) >= 1000u) {
            rl->drop_window_ms = now_ms;
            rl->drops = 0u;
        }
        if (rl->drops < UINT16_MAX) rl->drops++;
        if (rl->drops > abuse_lim) {
            rl->flags |= SH_RL_FLAG_ABUSE_CLOSED;
            return SH_RL_CLOSE_ABUSE;
        }
        return SH_RL_DENY_GENERAL;
    }

    if (is_heavy) {
        if (!rl_bucket_take(&rl->heavy_last_ms, &rl->heavy_tokens_milli, now_ms, hvy_rate, hvy_burst)) {
            return SH_RL_DENY_HEAVY;
        }
    }
    return SH_RL_ALLOW;
}
