/* src/core/lobby.c — Pure C23 Zero-Dependency Coop Lobby, Matchmaking & Cluster Directory Engine */

#include "stronghold/sh_lobby.h"
#include "stronghold/sh_versions.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Internal Hashing, String & JSON Utilities
 * ========================================================================= */

static inline uint64_t sh_mix64(uint64_t x) {
    x += UINT64_C(0x9e3779b97f4a7c15);
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static inline uint32_t sh_hash32(uint32_t x) {
    x ^= x >> 16;
    x *= UINT32_C(0x7feb352d);
    x ^= x >> 15;
    x *= UINT32_C(0x846ca68b);
    x ^= x >> 16;
    return x;
}

static uint64_t sh_fnv1a_str(const char *s) {
    uint64_t h = UINT64_C(14695981039346656037);
    if (!s) return h;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint64_t)(*p);
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static uint32_t sh_next_pow2(uint32_t n) {
    if (n < 16u) return 16u;
    n--;
    n |= n >> 1;
    n |= n >> 2;
    n |= n >> 4;
    n |= n >> 8;
    n |= n >> 16;
    return n + 1u;
}

static void sh_strlcpy_safe(char *dst, size_t dst_cap, const char *src) {
    if (!dst || dst_cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0;
    while (i + 1 < dst_cap && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* Dynamic JSON writer (works on either fixed buffer or growable heap buffer) */
typedef struct ShJsonBuf {
    char  *data;
    size_t len;
    size_t cap;
    bool   heap;
    bool   oom;
} ShJsonBuf;

static bool jb_reserve(ShJsonBuf *jb, size_t extra) {
    if (jb->oom) return false;
    size_t need = jb->len + extra + 1u;
    if (need <= jb->cap) return true;
    if (!jb->heap) return false;
    size_t ncap = jb->cap ? jb->cap : 256u;
    while (ncap < need) {
        if (ncap > (SIZE_MAX >> 1)) {
            jb->oom = true;
            return false;
        }
        ncap <<= 1;
    }
    char *nd = (char *)realloc(jb->data, ncap);
    if (!nd) {
        jb->oom = true;
        return false;
    }
    jb->data = nd;
    jb->cap = ncap;
    return true;
}

static void jb_raw(ShJsonBuf *jb, const char *s, size_t n) {
    if (jb->heap && !jb_reserve(jb, n)) return;
    if (jb->data && jb->len + n < jb->cap) {
        memcpy(jb->data + jb->len, s, n);
    } else if (jb->data && jb->len < jb->cap) {
        size_t avail = jb->cap - 1u - jb->len;
        if (avail > 0) memcpy(jb->data + jb->len, s, avail);
    }
    jb->len += n;
}

static inline void jb_lit(ShJsonBuf *jb, const char *s) {
    jb_raw(jb, s, strlen(s));
}

static inline void jb_char(ShJsonBuf *jb, char c) {
    jb_raw(jb, &c, 1u);
}

static void jb_u64(ShJsonBuf *jb, uint64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%llu", (unsigned long long)v);
    if (n > 0) jb_raw(jb, tmp, (size_t)n);
}

static void jb_i64(ShJsonBuf *jb, int64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%lld", (long long)v);
    if (n > 0) jb_raw(jb, tmp, (size_t)n);
}

static void jb_mul_x100(ShJsonBuf *jb, uint16_t mul_x100) {
    switch (mul_x100) {
        case 125: jb_lit(jb, "1.25"); break;
        case 150: jb_lit(jb, "1.5"); break;
        case 200: jb_lit(jb, "2"); break;
        case 250: jb_lit(jb, "2.5"); break;
        case 300: jb_lit(jb, "3"); break;
        case 500: jb_lit(jb, "5"); break;
        default:  jb_lit(jb, "1"); break;
    }
}

static void jb_str(ShJsonBuf *jb, const char *s) {
    static const char HEX[] = "0123456789abcdef";
    jb_char(jb, '"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            unsigned char c = *p;
            if (c == '"' || c == '\\') {
                char esc[2] = { '\\', (char)c };
                jb_raw(jb, esc, 2u);
            } else if (c == '\b') {
                jb_raw(jb, "\\b", 2u);
            } else if (c == '\f') {
                jb_raw(jb, "\\f", 2u);
            } else if (c == '\n') {
                jb_raw(jb, "\\n", 2u);
            } else if (c == '\r') {
                jb_raw(jb, "\\r", 2u);
            } else if (c == '\t') {
                jb_raw(jb, "\\t", 2u);
            } else if (c < 0x20u) {
                char esc[6] = { '\\', 'u', '0', '0', HEX[(c >> 4) & 0xFu], HEX[c & 0xFu] };
                jb_raw(jb, esc, 6u);
            } else {
                jb_char(jb, (char)c);
            }
        }
    }
    jb_char(jb, '"');
}

static void jb_finish(ShJsonBuf *jb) {
    if (!jb->data || jb->cap == 0) return;
    size_t pos = jb->len < jb->cap ? jb->len : jb->cap - 1u;
    jb->data[pos] = '\0';
}

static const char *sh_diff_str(uint8_t d) {
    switch (d) {
        case SH_DIFF_FUNNY:  return "FUNNY";
        case SH_DIFF_NORMAL: return "NORMAL";
        case SH_DIFF_HARD:   return "HARD";
        case SH_DIFF_ABYSS:  return "ABYSS";
        default:             return "FUNNY";
    }
}

SH_API const char *sh_lobby_mode_id(uint8_t mode, uint8_t difficulty) {
    if (mode == SH_ROOM_SOLO) {
        switch (difficulty) {
            case SH_DIFF_FUNNY:  return "mode_single_funny";
            case SH_DIFF_NORMAL: return "mode_single_normal";
            case SH_DIFF_HARD:   return "mode_single_hard";
            case SH_DIFF_ABYSS:  return "mode_single_abyss";
            default:             return "mode_single_funny";
        }
    }
    switch (difficulty) {
        case SH_DIFF_FUNNY:  return "mode_multi_funny";
        case SH_DIFF_NORMAL: return "mode_multi_normal";
        case SH_DIFF_HARD:   return "mode_multi_hard";
        case SH_DIFF_ABYSS:  return "mode_multi_abyss";
        default:             return "mode_multi_normal";
    }
}

static bool sh_parse_mode_id(const char *mode_id, uint8_t *out_mode, uint8_t *out_diff) {
    if (!mode_id || !mode_id[0]) return false;
    uint8_t mode = SH_ROOM_COOP;
    const char *suf = NULL;
    if (strncmp(mode_id, "mode_single_", 12) == 0) {
        mode = SH_ROOM_SOLO;
        suf = mode_id + 12;
    } else if (strncmp(mode_id, "mode_multi_", 11) == 0) {
        mode = SH_ROOM_COOP;
        suf = mode_id + 11;
    } else {
        return false;
    }
    uint8_t diff = SH_DIFF_NORMAL;
    if (strcmp(suf, "funny") == 0)       diff = SH_DIFF_FUNNY;
    else if (strcmp(suf, "normal") == 0) diff = SH_DIFF_NORMAL;
    else if (strcmp(suf, "hard") == 0)   diff = SH_DIFF_HARD;
    else if (strcmp(suf, "abyss") == 0)  diff = SH_DIFF_ABYSS;
    else return false;
    if (out_mode) *out_mode = mode;
    if (out_diff) *out_diff = diff;
    return true;
}

static void jb_experimental(ShJsonBuf *jb, uint32_t exp_flags, uint8_t mode, uint8_t capacity,
                            uint16_t hp_mul_x100, uint16_t atk_mul_x100,
                            const ShEnemyHpSeg *hp_plan, uint8_t hp_plan_len) {
    uint32_t f = sh_exp_canonicalize(exp_flags, mode, capacity);
    jb_lit(jb, "{\"revivalEnabled\":");
    jb_lit(jb, (f & SH_EXP_REVIVAL) ? "true" : "false");
    jb_lit(jb, ",\"disableSharedPool\":");
    jb_lit(jb, (f & SH_EXP_DISABLE_SHARED) ? "true" : "false");
    if (mode == SH_ROOM_COOP && capacity != SH_LOBBY_DEFAULT_CAPACITY) {
        jb_lit(jb, ",\"playerCapacity\":");
        jb_u64(jb, capacity);
    }
    if (f & SH_EXP_DISABLE_DUCK_LORD) jb_lit(jb, ",\"disableDuckLord\":true");
    if (f & SH_EXP_DISABLE_LAYER_CAP) jb_lit(jb, ",\"disableLayerCap\":true");
    if (f & SH_EXP_DISABLE_HIT_LIMIT) jb_lit(jb, ",\"disableHitLimit\":true");
    if (hp_plan && hp_plan_len >= 2u && hp_plan_len <= SH_MAX_HP_PLAN_SEGS) {
        jb_lit(jb, ",\"enemyHpPlan\":[");
        for (uint8_t i = 0u; i < hp_plan_len; i++) {
            if (i > 0u) jb_char(jb, ',');
            jb_char(jb, '[');
            jb_u64(jb, hp_plan[i].from_round);
            jb_char(jb, ',');
            jb_mul_x100(jb, hp_plan[i].mul_x100);
            jb_char(jb, ']');
        }
        jb_char(jb, ']');
    } else if (hp_mul_x100 != 0 && hp_mul_x100 != 100) {
        jb_lit(jb, ",\"enemyHpMul\":");
        jb_mul_x100(jb, hp_mul_x100);
    }
    if (atk_mul_x100 != 0 && atk_mul_x100 != 100) {
        jb_lit(jb, ",\"enemyAtkMul\":");
        jb_mul_x100(jb, atk_mul_x100);
    }
    if (f & SH_EXP_COLLAB_OPS)         jb_lit(jb, ",\"collabOps\":true");
    if (f & SH_EXP_CONSOLE)            jb_lit(jb, ",\"console\":true");
    if (f & SH_EXP_UNITE_HUMANS_FIRST) jb_lit(jb, ",\"uniteHumansFirst\":true");
    if (f & SH_EXP_STATIC_POOL_SPLIT)  jb_lit(jb, ",\"staticPoolSplit\":true");
    if (f & SH_EXP_ELO)                jb_lit(jb, ",\"elo\":true");
    jb_char(jb, '}');
}

SH_API size_t sh_lobby_format_experimental_json(uint32_t exp_flags, uint8_t mode, uint8_t capacity,
                                                uint16_t hp_mul_x100, uint16_t atk_mul_x100,
                                                const ShEnemyHpSeg *hp_plan, uint8_t hp_plan_len,
                                                char *buf, size_t cap) {
    if (!buf || cap == 0u) return 0u;
    ShJsonBuf jb = { buf, 0u, cap, false, false };
    jb_experimental(&jb, exp_flags, mode, capacity, hp_mul_x100, atk_mul_x100, hp_plan, hp_plan_len);
    if (jb.len < cap) buf[jb.len] = '\0';
    else buf[cap - 1u] = '\0';
    return jb.oom ? 0u : jb.len;
}

/* =========================================================================
 * Helper Utilities (Public API)
 * ========================================================================= */

static inline bool is_code_char(char c) {
    return c >= 'A' && c <= 'Z' && c != 'I' && c != 'O';
}

SH_API bool sh_room_code_valid(const char *code4) {
    if (!code4) return false;
    return is_code_char(code4[0]) && is_code_char(code4[1]) &&
           is_code_char(code4[2]) && is_code_char(code4[3]) && code4[4] == '\0';
}

SH_API uint32_t sh_room_code_pack(const char *code4) {
    if (!sh_room_code_valid(code4)) return 0u;
    return ((uint32_t)(uint8_t)code4[0]) |
           ((uint32_t)(uint8_t)code4[1] << 8) |
           ((uint32_t)(uint8_t)code4[2] << 16) |
           ((uint32_t)(uint8_t)code4[3] << 24);
}

SH_API void sh_room_code_unpack(uint32_t code_key, char out_code[5]) {
    if (!out_code) return;
    out_code[0] = (char)(code_key & 0xFFu);
    out_code[1] = (char)((code_key >> 8) & 0xFFu);
    out_code[2] = (char)((code_key >> 16) & 0xFFu);
    out_code[3] = (char)((code_key >> 24) & 0xFFu);
    out_code[4] = '\0';
}

SH_API bool sh_exp_valid_capacity(uint8_t mode, uint8_t capacity) {
    if (mode == SH_ROOM_SOLO) return capacity == 1u;
    if (mode == SH_ROOM_COOP) {
        return capacity == 4u || capacity == 8u || capacity == 12u ||
               capacity == 16u || capacity == 20u;
    }
    return false;
}

SH_API bool sh_exp_valid_multiplier(uint16_t mul_x100) {
    return mul_x100 == 0u || mul_x100 == 100u || mul_x100 == 125u ||
           mul_x100 == 150u || mul_x100 == 200u || mul_x100 == 250u ||
           mul_x100 == 300u || mul_x100 == 500u;
}

static inline uint16_t norm_mul(uint16_t mul_x100) {
    return mul_x100 == 0u ? 100u : mul_x100;
}

SH_API uint32_t sh_exp_canonicalize(uint32_t exp_flags, uint8_t mode, uint8_t capacity) {
    uint32_t f = exp_flags & SH_EXP_ALL_VALID_MASK;
    if (mode != SH_ROOM_COOP || capacity <= SH_LOBBY_DEFAULT_CAPACITY) {
        f &= ~SH_EXP_DISABLE_DUCK_LORD;
    }
    if (f & SH_EXP_DISABLE_SHARED) {
        f &= ~SH_EXP_STATIC_POOL_SPLIT;
    }
    return f;
}

SH_API bool sh_exp_rule_changed(uint32_t exp_flags, uint16_t hp_mul_x100, uint16_t atk_mul_x100) {
    return (exp_flags & SH_EXP_ALL_VALID_MASK) != 0u ||
           norm_mul(hp_mul_x100) != 100u ||
           norm_mul(atk_mul_x100) != 100u;
}

SH_API bool sh_exp_valid_hp_plan(const ShEnemyHpSeg *plan, uint8_t len) {
    if (len == 0u) return true;
    if (!plan || len > SH_MAX_HP_PLAN_SEGS) return false;
    uint8_t last = 0u;
    for (uint8_t i = 0u; i < len; i++) {
        uint8_t fr = plan[i].from_round;
        if (fr < 1u || fr > 20u) return false;
        if (i == 0u ? (fr != 1u) : (fr <= last)) return false;
        if (plan[i].mul_x100 == 0u || !sh_exp_valid_multiplier(plan[i].mul_x100)) return false;
        last = fr;
    }
    return true;
}

SH_API uint8_t sh_exp_canonical_hp_plan(const ShEnemyHpSeg *in, uint8_t in_len,
                                        ShEnemyHpSeg *out, uint16_t *out_flat_mul) {
    if (!in || in_len == 0u || !sh_exp_valid_hp_plan(in, in_len)) return 0u;
    bool all_same = true;
    for (uint8_t i = 1u; i < in_len; i++) {
        if (in[i].mul_x100 != in[0].mul_x100) { all_same = false; break; }
    }
    if (all_same) {
        if (out_flat_mul) *out_flat_mul = norm_mul(in[0].mul_x100);
        return 0u;
    }
    if (out) {
        for (uint8_t i = 0u; i < in_len; i++) {
            out[i].from_round = in[i].from_round;
            out[i].mul_x100 = norm_mul(in[i].mul_x100);
        }
    }
    if (out_flat_mul) *out_flat_mul = 100u;
    return in_len;
}

SH_API uint16_t sh_exp_hp_mul_for_round(uint16_t hp_mul_x100, const ShEnemyHpSeg *plan,
                                        uint8_t plan_len, int32_t round) {
    if (plan && plan_len >= 2u && plan_len <= SH_MAX_HP_PLAN_SEGS) {
        int32_t r = (round >= 1) ? round : 1;
        uint16_t m = norm_mul(plan[0].mul_x100);
        for (uint8_t i = 0u; i < plan_len; i++) {
            if (r >= (int32_t)plan[i].from_round) m = norm_mul(plan[i].mul_x100);
        }
        return m;
    }
    return norm_mul(hp_mul_x100);
}

static uint64_t hp_plan_hash28(const ShEnemyHpSeg *plan, uint8_t len) {
    if (!plan || len < 2u || len > SH_MAX_HP_PLAN_SEGS) return 0u;
    uint32_t h = 2166136261u;
    for (uint8_t i = 0u; i < len; i++) {
        h ^= (uint32_t)plan[i].from_round;
        h *= 16777619u;
        h ^= (uint32_t)(plan[i].mul_x100 & 0xFFu);
        h *= 16777619u;
        h ^= (uint32_t)((plan[i].mul_x100 >> 8) & 0xFFu);
        h *= 16777619u;
    }
    uint64_t h28 = (uint64_t)(h & 0x0FFFFFFFu);
    return h28 ? h28 : 1u;
}

SH_API uint64_t sh_exp_option_key_ex(uint32_t exp_flags, uint8_t capacity,
                                     uint16_t hp_mul_x100, uint16_t atk_mul_x100,
                                     const ShEnemyHpSeg *hp_plan, uint8_t hp_plan_len) {
    uint32_t f = sh_exp_canonicalize(exp_flags, SH_ROOM_COOP, capacity);
    uint16_t flat_hp = norm_mul(hp_mul_x100);
    ShEnemyHpSeg cplan[SH_MAX_HP_PLAN_SEGS];
    uint8_t clen = (hp_plan && hp_plan_len > 0u)
                       ? sh_exp_canonical_hp_plan(hp_plan, hp_plan_len, cplan, &flat_hp)
                       : 0u;
    uint64_t hp = (clen >= 2u) ? 100u : (flat_hp & 0x3FFu);
    uint64_t atk = norm_mul(atk_mul_x100) & 0x3FFu;
    uint64_t cap = ((uint64_t)capacity) & 0x1Fu;
    uint64_t ph = hp_plan_hash28(cplan, clen);
    /* Non-zero sentinel bit 63 ensures valid option keys never equal 0 (NONE). */
    return (UINT64_C(1) << 63) |
           ((uint64_t)f) |
           (cap << 10) |
           (hp << 15) |
           (atk << 25) |
           (ph << 35);
}

SH_API uint64_t sh_exp_option_key(uint32_t exp_flags, uint8_t capacity,
                                  uint16_t hp_mul_x100, uint16_t atk_mul_x100) {
    return sh_exp_option_key_ex(exp_flags, capacity, hp_mul_x100, atk_mul_x100, NULL, 0u);
}

SH_API bool sh_exp_key_is_ruled(uint64_t option_key) {
    uint32_t f = (uint32_t)(option_key & 0x3FFu);
    uint16_t hp = (uint16_t)((option_key >> 15) & 0x3FFu);
    uint16_t atk = (uint16_t)((option_key >> 25) & 0x3FFu);
    uint64_t ph = (option_key >> 35) & 0x0FFFFFFFu;
    return f != 0u || hp != 100u || atk != 100u || ph != 0u;
}

/* =========================================================================
 * Open-Addressing Maps (Knuth 6.4R Backward-Shift Deletion — Zero Tombstones)
 * ========================================================================= */

typedef struct U32MapSlot {
    uint32_t key;
    uint32_t hash;
    int32_t  val;
    uint8_t  used;
} U32MapSlot;

typedef struct U32Map {
    U32MapSlot *slots;
    uint32_t    cap;
    uint32_t    count;
} U32Map;

static bool u32map_init(U32Map *m, uint32_t cap_hint) {
    uint32_t cap = sh_next_pow2(cap_hint);
    m->slots = (U32MapSlot *)calloc(cap, sizeof(U32MapSlot));
    if (!m->slots) return false;
    m->cap = cap;
    m->count = 0;
    return true;
}

static void u32map_free(U32Map *m) {
    free(m->slots);
    m->slots = NULL;
    m->cap = 0;
    m->count = 0;
}

static bool u32map_grow(U32Map *m) {
    uint32_t ncap = m->cap ? (m->cap << 1) : 16u;
    U32MapSlot *ns = (U32MapSlot *)calloc(ncap, sizeof(U32MapSlot));
    if (!ns) return false;
    uint32_t mask = ncap - 1u;
    for (uint32_t i = 0; i < m->cap; i++) {
        if (!m->slots[i].used) continue;
        uint32_t pos = m->slots[i].hash & mask;
        while (ns[pos].used) pos = (pos + 1u) & mask;
        ns[pos] = m->slots[i];
    }
    free(m->slots);
    m->slots = ns;
    m->cap = ncap;
    return true;
}

static bool u32map_put(U32Map *m, uint32_t key, int32_t val) {
    if ((m->count + 1u) * 10u >= m->cap * 7u) {
        if (!u32map_grow(m)) return false;
    }
    uint32_t h = sh_hash32(key);
    uint32_t mask = m->cap - 1u;
    uint32_t pos = h & mask;
    while (m->slots[pos].used) {
        if (m->slots[pos].key == key) {
            m->slots[pos].val = val;
            return true;
        }
        pos = (pos + 1u) & mask;
    }
    m->slots[pos] = (U32MapSlot){ .key = key, .hash = h, .val = val, .used = 1u };
    m->count++;
    return true;
}

static int32_t u32map_get(const U32Map *m, uint32_t key) {
    if (!m->slots || m->count == 0) return -1;
    uint32_t h = sh_hash32(key);
    uint32_t mask = m->cap - 1u;
    uint32_t pos = h & mask;
    while (m->slots[pos].used) {
        if (m->slots[pos].key == key) return m->slots[pos].val;
        pos = (pos + 1u) & mask;
    }
    return -1;
}

static void u32map_del(U32Map *m, uint32_t key) {
    if (!m->slots || m->count == 0) return;
    uint32_t h = sh_hash32(key);
    uint32_t mask = m->cap - 1u;
    uint32_t pos = h & mask;
    while (m->slots[pos].used) {
        if (m->slots[pos].key == key) {
            uint32_t hole = pos;
            uint32_t scan = (hole + 1u) & mask;
            while (m->slots[scan].used) {
                uint32_t ideal = m->slots[scan].hash & mask;
                if (((hole - ideal) & mask) < ((scan - ideal) & mask)) {
                    m->slots[hole] = m->slots[scan];
                    hole = scan;
                }
                scan = (scan + 1u) & mask;
            }
            m->slots[hole].used = 0u;
            m->count--;
            return;
        }
        pos = (pos + 1u) & mask;
    }
}

/* AddrCapMap: uint64_t addr_hash -> { rooms, matches, bots } */
typedef struct AddrCapSlot {
    uint64_t key;
    uint64_t hash;
    uint32_t rooms;
    uint32_t matches;
    uint32_t bots;
    uint8_t  used;
} AddrCapSlot;

typedef struct AddrCapMap {
    AddrCapSlot *slots;
    uint32_t     cap;
    uint32_t     count;
} AddrCapMap;

static bool addrmap_init(AddrCapMap *m, uint32_t cap_hint) {
    uint32_t cap = sh_next_pow2(cap_hint);
    m->slots = (AddrCapSlot *)calloc(cap, sizeof(AddrCapSlot));
    if (!m->slots) return false;
    m->cap = cap;
    m->count = 0;
    return true;
}

static void addrmap_free(AddrCapMap *m) {
    free(m->slots);
    m->slots = NULL;
    m->cap = 0;
    m->count = 0;
}

static bool addrmap_grow(AddrCapMap *m) {
    uint32_t ncap = m->cap ? (m->cap << 1) : 64u;
    AddrCapSlot *ns = (AddrCapSlot *)calloc(ncap, sizeof(AddrCapSlot));
    if (!ns) return false;
    uint32_t mask = ncap - 1u;
    for (uint32_t i = 0; i < m->cap; i++) {
        if (!m->slots[i].used) continue;
        uint32_t pos = (uint32_t)(m->slots[i].hash & mask);
        while (ns[pos].used) pos = (pos + 1u) & mask;
        ns[pos] = m->slots[i];
    }
    free(m->slots);
    m->slots = ns;
    m->cap = ncap;
    return true;
}

static const AddrCapSlot *addrmap_find(const AddrCapMap *m, uint64_t key) {
    if (!key || !m->slots || m->count == 0) return NULL;
    uint64_t h = sh_mix64(key);
    uint32_t mask = m->cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (m->slots[pos].used) {
        if (m->slots[pos].key == key) return &m->slots[pos];
        pos = (pos + 1u) & mask;
    }
    return NULL;
}

static void addrmap_del_pos(AddrCapMap *m, uint32_t pos) {
    uint32_t mask = m->cap - 1u;
    uint32_t hole = pos;
    uint32_t scan = (hole + 1u) & mask;
    while (m->slots[scan].used) {
        uint32_t ideal = (uint32_t)(m->slots[scan].hash & mask);
        if (((hole - ideal) & mask) < ((scan - ideal) & mask)) {
            m->slots[hole] = m->slots[scan];
            hole = scan;
        }
        scan = (scan + 1u) & mask;
    }
    m->slots[hole].used = 0u;
    m->count--;
}

static void addrmap_add(AddrCapMap *m, uint64_t key, int32_t d_rooms, int32_t d_matches, int32_t d_bots) {
    if (!key) return;
    if ((m->count + 1u) * 10u >= m->cap * 7u) {
        if (!addrmap_grow(m)) return;
    }
    uint64_t h = sh_mix64(key);
    uint32_t mask = m->cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (m->slots[pos].used) {
        if (m->slots[pos].key == key) {
            int64_t r = (int64_t)m->slots[pos].rooms + d_rooms;
            int64_t mt = (int64_t)m->slots[pos].matches + d_matches;
            int64_t b = (int64_t)m->slots[pos].bots + d_bots;
            m->slots[pos].rooms = r > 0 ? (uint32_t)r : 0u;
            m->slots[pos].matches = mt > 0 ? (uint32_t)mt : 0u;
            m->slots[pos].bots = b > 0 ? (uint32_t)b : 0u;
            if (m->slots[pos].rooms == 0u && m->slots[pos].matches == 0u && m->slots[pos].bots == 0u) {
                addrmap_del_pos(m, pos);
            }
            return;
        }
        pos = (pos + 1u) & mask;
    }
    if (d_rooms <= 0 && d_matches <= 0 && d_bots <= 0) return;
    m->slots[pos] = (AddrCapSlot){
        .key = key,
        .hash = h,
        .rooms = d_rooms > 0 ? (uint32_t)d_rooms : 0u,
        .matches = d_matches > 0 ? (uint32_t)d_matches : 0u,
        .bots = d_bots > 0 ? (uint32_t)d_bots : 0u,
        .used = 1u
    };
    m->count++;
}

/* PlayerIdMap: player_id -> session_idx (references lobby->sessions[val].player_id) */
typedef struct PidSlot {
    uint64_t hash;
    int32_t  session_idx;
    uint8_t  used;
} PidSlot;

typedef struct PidMap {
    PidSlot *slots;
    uint32_t cap;
    uint32_t count;
} PidMap;

static bool pidmap_init(PidMap *m, uint32_t cap_hint) {
    uint32_t cap = sh_next_pow2(cap_hint);
    m->slots = (PidSlot *)calloc(cap, sizeof(PidSlot));
    if (!m->slots) return false;
    m->cap = cap;
    m->count = 0;
    return true;
}

static void pidmap_free(PidMap *m) {
    free(m->slots);
    m->slots = NULL;
    m->cap = 0;
    m->count = 0;
}

static bool pidmap_grow(PidMap *m) {
    uint32_t ncap = m->cap ? (m->cap << 1) : 64u;
    PidSlot *ns = (PidSlot *)calloc(ncap, sizeof(PidSlot));
    if (!ns) return false;
    uint32_t mask = ncap - 1u;
    for (uint32_t i = 0; i < m->cap; i++) {
        if (!m->slots[i].used) continue;
        uint32_t pos = (uint32_t)(m->slots[i].hash & mask);
        while (ns[pos].used) pos = (pos + 1u) & mask;
        ns[pos] = m->slots[i];
    }
    free(m->slots);
    m->slots = ns;
    m->cap = ncap;
    return true;
}

static int32_t pidmap_find(const PidMap *m, const ShSession *sessions, const char *player_id) {
    if (!m->slots || m->count == 0 || !player_id) return -1;
    uint64_t h = sh_fnv1a_str(player_id);
    uint32_t mask = m->cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (m->slots[pos].used) {
        if (m->slots[pos].hash == h) {
            int32_t idx = m->slots[pos].session_idx;
            if (strcmp(sessions[idx].player_id, player_id) == 0) return idx;
        }
        pos = (pos + 1u) & mask;
    }
    return -1;
}

static bool pidmap_put(PidMap *m, const ShSession *sessions, const char *player_id, int32_t session_idx) {
    if ((m->count + 1u) * 10u >= m->cap * 7u) {
        if (!pidmap_grow(m)) return false;
    }
    uint64_t h = sh_fnv1a_str(player_id);
    uint32_t mask = m->cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (m->slots[pos].used) {
        if (m->slots[pos].hash == h &&
            strcmp(sessions[m->slots[pos].session_idx].player_id, player_id) == 0) {
            m->slots[pos].session_idx = session_idx;
            return true;
        }
        pos = (pos + 1u) & mask;
    }
    m->slots[pos] = (PidSlot){ .hash = h, .session_idx = session_idx, .used = 1u };
    m->count++;
    return true;
}

static void pidmap_del(PidMap *m, const ShSession *sessions, const char *player_id) {
    if (!m->slots || m->count == 0 || !player_id) return;
    uint64_t h = sh_fnv1a_str(player_id);
    uint32_t mask = m->cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (m->slots[pos].used) {
        if (m->slots[pos].hash == h &&
            strcmp(sessions[m->slots[pos].session_idx].player_id, player_id) == 0) {
            uint32_t hole = pos;
            uint32_t scan = (hole + 1u) & mask;
            while (m->slots[scan].used) {
                uint32_t ideal = (uint32_t)(m->slots[scan].hash & mask);
                if (((hole - ideal) & mask) < ((scan - ideal) & mask)) {
                    m->slots[hole] = m->slots[scan];
                    hole = scan;
                }
                scan = (scan + 1u) & mask;
            }
            m->slots[hole].used = 0u;
            m->count--;
            return;
        }
        pos = (pos + 1u) & mask;
    }
}

/* =========================================================================
 * Part A: O(1) Coop Lobby & Cap Registry Implementation
 * ========================================================================= */

typedef struct GraceHeapNode {
    int64_t deadline_ms;
    int32_t session_idx;
} GraceHeapNode;

struct ShLobby {
    ShLobbyCaps caps;
    int64_t     grace_ms;
    uint64_t    rng_state;
    uint64_t    presence_seq;

    /* Session slab */
    ShSession  *sessions;
    uint32_t   *session_gen;
    int32_t    *session_free;
    uint32_t    session_cap;
    uint32_t    session_free_cnt;
    uint32_t    session_used_cnt;
    uint32_t    online_count;
    PidMap      pid_map;

    /* Room slab */
    ShRoom     *rooms;
    int32_t    *room_free;
    uint32_t    room_cap;
    uint32_t    room_free_cnt;
    uint32_t    total_rooms;
    uint32_t    total_bots;
    U32Map      code_map;
    AddrCapMap  addr_caps;

    /* Indexed open listed rooms */
    int32_t        *listed_rooms;
    uint32_t        listed_count;
    uint32_t        listed_cap;
    uint64_t        list_dirty_gen;
    uint64_t        list_sorted_gen;
    uint32_t        list_cached_count;
    ShRoomListEntry list_cached_entries[SH_ROOM_LIST_MAX];
    uint64_t        list_json_gen;
    char           *list_json_buf;
    size_t          list_json_len;
    size_t          list_json_cap;

    /* Presence split arrays: lobby (1 Hz) vs in-match (10 s) */
    int32_t    *presence_lobby;
    uint32_t    presence_lobby_cnt;
    uint32_t    presence_lobby_cap;
    int32_t    *presence_match;
    uint32_t    presence_match_cnt;
    uint32_t    presence_match_cap;

    /* Grace disconnect min-heap */
    GraceHeapNode *grace_heap;
    uint32_t       grace_count;
    uint32_t       grace_cap;

    /* Official version registry & version-vote timing */
    const ShVersionSets *versions;
    int64_t              version_vote_ms;
    int64_t              version_retry_ms;
};

static bool room_needs_content(const ShRoom *r);
static void room_reset_content_states(ShRoom *r);
static bool sh_version_supported(const ShLobby *lobby, const char *version);

static uint64_t lobby_next_rand(ShLobby *lobby) {
    lobby->rng_state += UINT64_C(0x9e3779b97f4a7c15);
    return sh_mix64(lobby->rng_state);
}

static bool lobby_valid_session(const ShLobby *lobby, int32_t idx) {
    return lobby && idx >= 0 && (uint32_t)idx < lobby->session_cap && lobby->sessions[idx].active;
}

static bool lobby_valid_room(const ShLobby *lobby, int32_t idx) {
    return lobby && idx >= 0 && (uint32_t)idx < lobby->room_cap &&
           lobby->rooms[idx].active && !lobby->rooms[idx].disposed;
}

/* ---- Presence bucket helpers (O(1) swap-remove) ---- */

static bool presence_add_to_array(int32_t **arr, uint32_t *cnt, uint32_t *cap, int32_t sidx, int32_t *out_slot) {
    if (*cnt >= *cap) {
        uint32_t ncap = *cap ? (*cap << 1) : 256u;
        int32_t *na = (int32_t *)realloc(*arr, (size_t)ncap * sizeof(int32_t));
        if (!na) return false;
        *arr = na;
        *cap = ncap;
    }
    *out_slot = (int32_t)(*cnt);
    (*arr)[(*cnt)++] = sidx;
    return true;
}

static void presence_remove(ShLobby *lobby, int32_t sidx) {
    ShSession *s = &lobby->sessions[sidx];
    if (s->presence_bucket == 0u || s->presence_slot < 0) return;
    int32_t *arr = (s->presence_bucket == 1u) ? lobby->presence_lobby : lobby->presence_match;
    uint32_t *cnt = (s->presence_bucket == 1u) ? &lobby->presence_lobby_cnt : &lobby->presence_match_cnt;
    uint32_t slot = (uint32_t)s->presence_slot;
    uint32_t last = (*cnt) - 1u;
    if (slot != last) {
        int32_t moved = arr[last];
        arr[slot] = moved;
        lobby->sessions[moved].presence_slot = (int32_t)slot;
    }
    (*cnt)--;
    s->presence_slot = -1;
    s->presence_bucket = 0u;
}

static void presence_sync_session(ShLobby *lobby, int32_t sidx) {
    ShSession *s = &lobby->sessions[sidx];
    uint8_t want = !s->connected ? 0u : (s->in_match ? 2u : 1u);
    if (s->presence_bucket == want) return;
    presence_remove(lobby, sidx);
    if (want == 1u) {
        if (presence_add_to_array(&lobby->presence_lobby, &lobby->presence_lobby_cnt,
                                  &lobby->presence_lobby_cap, sidx, &s->presence_slot)) {
            s->presence_bucket = 1u;
        }
    } else if (want == 2u) {
        if (presence_add_to_array(&lobby->presence_match, &lobby->presence_match_cnt,
                                  &lobby->presence_match_cap, sidx, &s->presence_slot)) {
            s->presence_bucket = 2u;
        }
    }
}

/* ---- Grace Min-Heap (O(log N)) ---- */

static void grace_heap_swap(ShLobby *lobby, uint32_t a, uint32_t b) {
    GraceHeapNode tmp = lobby->grace_heap[a];
    lobby->grace_heap[a] = lobby->grace_heap[b];
    lobby->grace_heap[b] = tmp;
    lobby->sessions[lobby->grace_heap[a].session_idx].grace_heap_idx = (int32_t)a;
    lobby->sessions[lobby->grace_heap[b].session_idx].grace_heap_idx = (int32_t)b;
}

static void grace_heap_sift_up(ShLobby *lobby, uint32_t i) {
    while (i > 0u) {
        uint32_t p = (i - 1u) >> 1;
        if (lobby->grace_heap[i].deadline_ms >= lobby->grace_heap[p].deadline_ms) break;
        grace_heap_swap(lobby, i, p);
        i = p;
    }
}

static void grace_heap_sift_down(ShLobby *lobby, uint32_t i) {
    for (;;) {
        uint32_t l = (i << 1) + 1u;
        uint32_t r = l + 1u;
        uint32_t best = i;
        if (l < lobby->grace_count &&
            lobby->grace_heap[l].deadline_ms < lobby->grace_heap[best].deadline_ms) {
            best = l;
        }
        if (r < lobby->grace_count &&
            lobby->grace_heap[r].deadline_ms < lobby->grace_heap[best].deadline_ms) {
            best = r;
        }
        if (best == i) break;
        grace_heap_swap(lobby, i, best);
        i = best;
    }
}

static void grace_clear(ShLobby *lobby, int32_t sidx) {
    ShSession *s = &lobby->sessions[sidx];
    if (s->grace_heap_idx < 0) return;
    uint32_t idx = (uint32_t)s->grace_heap_idx;
    uint32_t last = lobby->grace_count - 1u;
    if (idx != last) {
        grace_heap_swap(lobby, idx, last);
    }
    lobby->grace_count--;
    s->grace_heap_idx = -1;
    s->grace_deadline_ms = 0;
    if (idx < lobby->grace_count) {
        grace_heap_sift_up(lobby, idx);
        grace_heap_sift_down(lobby, idx);
    }
}

static void grace_schedule(ShLobby *lobby, int32_t sidx, int64_t deadline_ms) {
    ShSession *s = &lobby->sessions[sidx];
    if (s->grace_heap_idx >= 0) {
        uint32_t idx = (uint32_t)s->grace_heap_idx;
        s->grace_deadline_ms = deadline_ms;
        lobby->grace_heap[idx].deadline_ms = deadline_ms;
        grace_heap_sift_up(lobby, idx);
        grace_heap_sift_down(lobby, idx);
        return;
    }
    if (lobby->grace_count >= lobby->grace_cap) {
        uint32_t ncap = lobby->grace_cap ? (lobby->grace_cap << 1) : 128u;
        GraceHeapNode *nh = (GraceHeapNode *)realloc(lobby->grace_heap, (size_t)ncap * sizeof(GraceHeapNode));
        if (!nh) return;
        lobby->grace_heap = nh;
        lobby->grace_cap = ncap;
    }
    uint32_t idx = lobby->grace_count++;
    lobby->grace_heap[idx] = (GraceHeapNode){ .deadline_ms = deadline_ms, .session_idx = sidx };
    s->grace_heap_idx = (int32_t)idx;
    s->grace_deadline_ms = deadline_ms;
    grace_heap_sift_up(lobby, idx);
}

/* ---- Room Listed Index Maintenance (O(1)) ---- */

static bool room_is_listable(const ShRoom *r) {
    return r->mode == SH_ROOM_COOP &&
           r->source == SH_SRC_PRIVATE &&
           !r->test &&
           !(r->exp_flags & SH_EXP_CONSOLE) &&
           r->capacity >= SH_ROOM_LIST_MIN_CAPACITY &&
           !r->modded;
}

static bool room_host_connected(const ShLobby *lobby, const ShRoom *r) {
    if (r->host_session_idx < 0) return false;
    for (uint8_t i = 0; i < r->capacity; i++) {
        const ShSeat *st = &r->seats[i];
        if (st->occupied && !st->is_bot && !st->left && st->session_idx == r->host_session_idx) {
            return st->connected != 0u;
        }
    }
    (void)lobby;
    return false;
}

static bool room_is_open_listed(const ShLobby *lobby, const ShRoom *r) {
    return r->active && !r->disposed && r->listed &&
           !r->in_match && !r->queued && !r->manual_pending &&
           room_is_listable(r) &&
           r->filled_count < r->capacity &&
           room_host_connected(lobby, r);
}

static void lobby_sync_listed(ShLobby *lobby, int32_t ridx) {
    ShRoom *r = &lobby->rooms[ridx];
    bool open = room_is_open_listed(lobby, r);
    bool was_listed = (r->listed_slot >= 0);
    if (open) {
        if (!was_listed) {
            if (lobby->listed_count >= lobby->listed_cap) {
                uint32_t ncap = lobby->listed_cap ? (lobby->listed_cap << 1) : 64u;
                int32_t *nl = (int32_t *)realloc(lobby->listed_rooms, (size_t)ncap * sizeof(int32_t));
                if (!nl) return;
                lobby->listed_rooms = nl;
                lobby->listed_cap = ncap;
            }
            r->listed_slot = (int32_t)lobby->listed_count;
            lobby->listed_rooms[lobby->listed_count++] = ridx;
        }
        lobby->list_dirty_gen++;
    } else if (was_listed) {
        uint32_t slot = (uint32_t)r->listed_slot;
        uint32_t last = lobby->listed_count - 1u;
        if (slot != last) {
            int32_t moved = lobby->listed_rooms[last];
            lobby->listed_rooms[slot] = moved;
            lobby->rooms[moved].listed_slot = (int32_t)slot;
        }
        lobby->listed_count--;
        r->listed_slot = -1;
        lobby->list_dirty_gen++;
    }
}

/* ---- Spectator Array Helpers (Inline + Dynamic Spill) ---- */

static ShSpectator *room_spec_ptr(ShRoom *r) {
    return r->spec_heap ? r->spec_heap : r->spec_inline;
}

static const ShSpectator *room_spec_cptr(const ShRoom *r) {
    return r->spec_heap ? r->spec_heap : r->spec_inline;
}

static int32_t room_find_spectator(const ShRoom *r, int32_t session_idx) {
    const ShSpectator *sp = room_spec_cptr(r);
    for (uint32_t i = 0; i < r->spectator_count; i++) {
        if (sp[i].session_idx == session_idx) return (int32_t)i;
    }
    return -1;
}

static bool room_push_spectator(ShRoom *r, const ShSpectator *spec) {
    if (r->spectator_count < SH_ROOM_INLINE_SPECS && !r->spec_heap) {
        r->spec_inline[r->spectator_count++] = *spec;
        return true;
    }
    if (r->spectator_count >= r->spectator_cap) {
        uint32_t ncap = r->spectator_cap ? (r->spectator_cap << 1) : 16u;
        if (ncap <= r->spectator_count) ncap = r->spectator_count + 8u;
        ShSpectator *ns = (ShSpectator *)realloc(r->spec_heap, (size_t)ncap * sizeof(ShSpectator));
        if (!ns) return false;
        if (!r->spec_heap && r->spectator_count > 0) {
            memcpy(ns, r->spec_inline, (size_t)r->spectator_count * sizeof(ShSpectator));
        }
        r->spec_heap = ns;
        r->spectator_cap = ncap;
    }
    r->spec_heap[r->spectator_count++] = *spec;
    return true;
}

static bool room_erase_spectator(ShRoom *r, int32_t session_idx) {
    int32_t pos = room_find_spectator(r, session_idx);
    if (pos < 0) return false;
    ShSpectator *sp = room_spec_ptr(r);
    for (uint32_t i = (uint32_t)pos; i + 1u < r->spectator_count; i++) {
        sp[i] = sp[i + 1u];
    }
    r->spectator_count--;
    return true;
}

/* ---- Room Addr Charge Helpers ---- */

static uint8_t dedup_addrs(const uint64_t *in, uint32_t count, uint64_t out[SH_LOBBY_MAX_SEATS]) {
    uint8_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t a = in[i];
        if (!a) continue;
        bool dup = false;
        for (uint8_t j = 0; j < n; j++) {
            if (out[j] == a) {
                dup = true;
                break;
            }
        }
        if (!dup && n < SH_LOBBY_MAX_SEATS) out[n++] = a;
    }
    return n;
}

static bool room_charges_addr(const ShRoom *r, uint64_t addr_hash) {
    if (!addr_hash) return false;
    for (uint8_t i = 0; i < r->charged_addr_count; i++) {
        if (r->charged_addrs[i] == addr_hash) return true;
    }
    return false;
}

static void room_apply_cap_delta(ShLobby *lobby, const ShRoom *r, int32_t d_rooms, int32_t d_bots) {
    for (uint8_t i = 0; i < r->charged_addr_count; i++) {
        addrmap_add(&lobby->addr_caps, r->charged_addrs[i], d_rooms, 0, d_bots);
    }
}

static void room_apply_match_delta(ShLobby *lobby, const ShRoom *r, int32_t d_matches) {
    for (uint8_t i = 0; i < r->match_addr_count; i++) {
        addrmap_add(&lobby->addr_caps, r->match_addrs[i], 0, d_matches, 0);
    }
}

/* ---- Lobby Create / Destroy ---- */

static bool lobby_grow_sessions(ShLobby *lobby, uint32_t new_cap) {
    ShSession *ns = (ShSession *)realloc(lobby->sessions, (size_t)new_cap * sizeof(ShSession));
    if (!ns) return false;
    lobby->sessions = ns;
    uint32_t *ng = (uint32_t *)realloc(lobby->session_gen, (size_t)new_cap * sizeof(uint32_t));
    if (!ng) return false;
    lobby->session_gen = ng;
    int32_t *nf = (int32_t *)realloc(lobby->session_free, (size_t)new_cap * sizeof(int32_t));
    if (!nf) return false;
    lobby->session_free = nf;
    for (uint32_t i = lobby->session_cap; i < new_cap; i++) {
        memset(&lobby->sessions[i], 0, sizeof(ShSession));
        lobby->sessions[i].room_idx = -1;
        lobby->sessions[i].seat_idx = -1;
        lobby->sessions[i].presence_slot = -1;
        lobby->sessions[i].grace_heap_idx = -1;
        lobby->session_gen[i] = 1u;
    }
    /* Push in reverse so low indices allocate first */
    for (uint32_t i = new_cap; i > lobby->session_cap; i--) {
        lobby->session_free[lobby->session_free_cnt++] = (int32_t)(i - 1u);
    }
    lobby->session_cap = new_cap;
    return true;
}

static bool lobby_grow_rooms(ShLobby *lobby, uint32_t new_cap) {
    ShRoom *nr = (ShRoom *)realloc(lobby->rooms, (size_t)new_cap * sizeof(ShRoom));
    if (!nr) return false;
    lobby->rooms = nr;
    int32_t *nf = (int32_t *)realloc(lobby->room_free, (size_t)new_cap * sizeof(int32_t));
    if (!nf) return false;
    lobby->room_free = nf;
    for (uint32_t i = lobby->room_cap; i < new_cap; i++) {
        memset(&lobby->rooms[i], 0, sizeof(ShRoom));
        lobby->rooms[i].host_session_idx = -1;
        lobby->rooms[i].listed_slot = -1;
    }
    for (uint32_t i = new_cap; i > lobby->room_cap; i--) {
        lobby->room_free[lobby->room_free_cnt++] = (int32_t)(i - 1u);
    }
    lobby->room_cap = new_cap;
    return true;
}

SH_API ShLobby *sh_lobby_create(uint32_t initial_sessions, uint32_t initial_rooms) {
    ShLobby *lobby = (ShLobby *)calloc(1, sizeof(ShLobby));
    if (!lobby) return NULL;
    lobby->grace_ms = SH_LOBBY_GRACE_MS_DEFAULT;
    lobby->rng_state = UINT64_C(0x53484c4f42425931);
    lobby->list_dirty_gen = 1u;
    lobby->list_sorted_gen = 0u;
    lobby->list_json_gen = 0u;

    uint32_t scap = initial_sessions ? initial_sessions : 256u;
    uint32_t rcap = initial_rooms ? initial_rooms : 128u;
    if (!pidmap_init(&lobby->pid_map, scap * 2u) ||
        !u32map_init(&lobby->code_map, rcap * 2u) ||
        !addrmap_init(&lobby->addr_caps, rcap * 2u) ||
        !lobby_grow_sessions(lobby, scap) ||
        !lobby_grow_rooms(lobby, rcap)) {
        sh_lobby_destroy(lobby);
        return NULL;
    }
    return lobby;
}

static char *sh_strdup_opt(const char *s) {
    return (s && s[0]) ? strdup(s) : NULL;
}

static void seat_free_settings(ShSeat *st) {
    if (!st) return;
    free(st->loadout_json);   st->loadout_json = NULL;
    free(st->ops_json);       st->ops_json = NULL;
    free(st->not_owned_json); st->not_owned_json = NULL;
    free(st->diy_json);       st->diy_json = NULL;
    free(st->skins_json);     st->skins_json = NULL;
    st->loadout_cs[0] = '\0';
    st->not_owned_cs[0] = '\0';
    st->diy_cs[0] = '\0';
}

static void session_free_settings(ShSession *s) {
    if (!s) return;
    free(s->loadout_json);   s->loadout_json = NULL;
    free(s->ops_json);       s->ops_json = NULL;
    free(s->not_owned_json); s->not_owned_json = NULL;
    free(s->diy_json);       s->diy_json = NULL;
    free(s->skins_json);     s->skins_json = NULL;
    s->loadout_cs[0] = '\0';
    s->not_owned_cs[0] = '\0';
    s->diy_cs[0] = '\0';
}

SH_API void sh_lobby_destroy(ShLobby *lobby) {
    if (!lobby) return;
    if (lobby->rooms) {
        for (uint32_t i = 0; i < lobby->room_cap; i++) {
            for (uint8_t si = 0; si < SH_LOBBY_MAX_SEATS; si++) {
                seat_free_settings(&lobby->rooms[i].seats[si]);
            }
            free(lobby->rooms[i].spec_heap);
            free(lobby->rooms[i].last_result_pub_json);
            free(lobby->rooms[i].last_result_json);
        }
    }
    if (lobby->sessions) {
        for (uint32_t i = 0; i < lobby->session_cap; i++) {
            session_free_settings(&lobby->sessions[i]);
        }
    }
    free(lobby->sessions);
    free(lobby->session_gen);
    free(lobby->session_free);
    free(lobby->rooms);
    free(lobby->room_free);
    free(lobby->listed_rooms);
    free(lobby->list_json_buf);
    free(lobby->presence_lobby);
    free(lobby->presence_match);
    free(lobby->grace_heap);
    pidmap_free(&lobby->pid_map);
    u32map_free(&lobby->code_map);
    addrmap_free(&lobby->addr_caps);
    free(lobby);
}

SH_API void sh_lobby_seed_rng(ShLobby *lobby, uint64_t seed) {
    if (!lobby) return;
    lobby->rng_state = seed ? seed : UINT64_C(0x53484c4f42425931);
}

SH_API void sh_lobby_set_caps(ShLobby *lobby, const ShLobbyCaps *caps) {
    if (!lobby || !caps) return;
    lobby->caps = *caps;
}

SH_API void sh_lobby_get_caps(const ShLobby *lobby, ShLobbyCaps *out_caps) {
    if (!lobby || !out_caps) return;
    *out_caps = lobby->caps;
}

SH_API void sh_lobby_set_grace_ms(ShLobby *lobby, int64_t grace_ms) {
    if (!lobby || grace_ms < 1) return;
    lobby->grace_ms = grace_ms;
}

/* ---- Session Lifecycle ---- */

static inline uint32_t make_session_handle(uint32_t slot, uint32_t gen) {
    uint32_t g = (gen & 0xFFFu);
    if (g == 0u) g = 1u;
    return (g << 20) | (slot & 0xFFFFFu);
}

SH_API int32_t sh_lobby_register_session(ShLobby *lobby, const char *player_id, const char *name,
                                         uint64_t addr_hash, bool owner, int64_t now_ms,
                                         ShLobbyErr *out_err) {
    if (out_err) *out_err = SH_LOBBY_OK;
    if (!lobby || !player_id || player_id[0] == '\0') {
        if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
        return -1;
    }
    int32_t existing = pidmap_find(&lobby->pid_map, lobby->sessions, player_id);
    if (existing >= 0) {
        ShSession *s = &lobby->sessions[existing];
        bool changed = false;
        if (name && name[0] && strcmp(s->name, name) != 0) {
            sh_strlcpy_safe(s->name, sizeof(s->name), name);
            changed = true;
        }
        uint8_t new_owner = owner ? 1u : 0u;
        if (s->owner != new_owner) {
            s->owner = new_owner;
            changed = true;
        }
        s->addr_hash = addr_hash;
        s->last_seen_ms = now_ms;
        if (changed && s->room_idx >= 0 && (uint32_t)s->room_idx < lobby->room_cap) {
            ShRoom *r = &lobby->rooms[s->room_idx];
            if (r->active) {
                if (s->is_spectator) {
                    ShSpectator *sps = room_spec_ptr(r);
                    for (uint32_t spi = 0u; spi < r->spectator_count; spi++) {
                        if (sps[spi].session_idx == existing) {
                            sh_strlcpy_safe(sps[spi].name, sizeof(sps[spi].name), s->name);
                            sps[spi].owner = s->owner;
                            r->dirty_gen++;
                            break;
                        }
                    }
                } else if (s->seat_idx >= 0 && s->seat_idx < (int8_t)r->capacity) {
                    ShSeat *st = &r->seats[s->seat_idx];
                    if (st->occupied && st->session_idx == existing) {
                        sh_strlcpy_safe(st->name, sizeof(st->name), s->name);
                        st->owner = s->owner;
                        r->dirty_gen++;
                    }
                }
            }
        }
        sh_lobby_set_connected(lobby, existing, true, now_ms);
        return existing;
    }
    if (lobby->caps.online_limit > 0u && lobby->online_count >= lobby->caps.online_limit) {
        if (out_err) *out_err = SH_LOBBY_ERR_SERVER_FULL;
        return -1;
    }
    if (lobby->session_free_cnt == 0u) {
        uint32_t ncap = lobby->session_cap ? (lobby->session_cap << 1) : 256u;
        if (ncap > 0xFFFFFu) {
            if (out_err) *out_err = SH_LOBBY_ERR_OOM;
            return -1;
        }
        if (!lobby_grow_sessions(lobby, ncap)) {
            if (out_err) *out_err = SH_LOBBY_ERR_OOM;
            return -1;
        }
    }
    int32_t idx = lobby->session_free[--lobby->session_free_cnt];
    ShSession *s = &lobby->sessions[idx];
    memset(s, 0, sizeof(ShSession));
    s->session_id = make_session_handle((uint32_t)idx, lobby->session_gen[idx]);
    s->room_idx = -1;
    s->seat_idx = -1;
    s->presence_slot = -1;
    s->grace_heap_idx = -1;
    s->last_seen_ms = now_ms;
    s->addr_hash = addr_hash;
    sh_strlcpy_safe(s->player_id, sizeof(s->player_id), player_id);
    sh_strlcpy_safe(s->name, sizeof(s->name), (name && name[0]) ? name : player_id);
    s->connected = 1u;
    s->owner = owner ? 1u : 0u;
    s->card.bg_x = -1;
    s->card.bg_y = -1;
    s->card.bg_zoom = -1;
    s->card.art_x = -1;
    s->card.art_y = -1;
    s->card.art_zoom = -1;
    s->active = 1u;

    if (!pidmap_put(&lobby->pid_map, lobby->sessions, s->player_id, idx)) {
        s->active = 0u;
        lobby->session_free[lobby->session_free_cnt++] = idx;
        if (out_err) *out_err = SH_LOBBY_ERR_OOM;
        return -1;
    }
    lobby->session_used_cnt++;
    lobby->online_count++;
    lobby->presence_seq++;
    presence_sync_session(lobby, idx);
    return idx;
}

SH_API void sh_lobby_unregister_session(ShLobby *lobby, int32_t session_idx, int64_t now_ms) {
    if (!lobby_valid_session(lobby, session_idx)) return;
    ShSession *s = &lobby->sessions[session_idx];
    if (s->room_idx >= 0) {
        sh_lobby_leave_room(lobby, session_idx, now_ms, NULL);
    }
    grace_clear(lobby, session_idx);
    presence_remove(lobby, session_idx);
    session_free_settings(s);
    if (s->connected) {
        s->connected = 0u;
        if (lobby->online_count > 0u) lobby->online_count--;
        lobby->presence_seq++;
    }
    pidmap_del(&lobby->pid_map, lobby->sessions, s->player_id);
    s->active = 0u;
    s->session_id = 0u;
    lobby->session_gen[session_idx]++;
    if ((lobby->session_gen[session_idx] & 0xFFFu) == 0u) lobby->session_gen[session_idx] = 1u;
    lobby->session_used_cnt--;
    lobby->session_free[lobby->session_free_cnt++] = session_idx;
}

SH_API int32_t sh_lobby_find_session_by_id(const ShLobby *lobby, uint32_t session_id) {
    if (!lobby || session_id == 0u) return -1;
    uint32_t slot = session_id & 0xFFFFFu;
    if (slot >= lobby->session_cap) return -1;
    const ShSession *s = &lobby->sessions[slot];
    return (s->active && s->session_id == session_id) ? (int32_t)slot : -1;
}

SH_API int32_t sh_lobby_find_session_by_player(const ShLobby *lobby, const char *player_id) {
    if (!lobby || !player_id) return -1;
    return pidmap_find(&lobby->pid_map, lobby->sessions, player_id);
}

SH_API const ShSession *sh_lobby_get_session(const ShLobby *lobby, int32_t session_idx) {
    if (!lobby_valid_session(lobby, session_idx)) return NULL;
    return &lobby->sessions[session_idx];
}

SH_API ShLobbyErr sh_lobby_set_connected(ShLobby *lobby, int32_t session_idx, bool connected, int64_t now_ms) {
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    ShSession *s = &lobby->sessions[session_idx];
    uint8_t c = connected ? 1u : 0u;
    if (s->connected == c) {
        if (connected) s->last_seen_ms = now_ms;
        return SH_LOBBY_OK;
    }
    s->connected = c;
    if (connected) {
        s->last_seen_ms = now_ms;
        s->disconnected_at_ms = 0;
        grace_clear(lobby, session_idx);
        lobby->online_count++;
    } else {
        s->disconnected_at_ms = now_ms;
        if (lobby->online_count > 0u) lobby->online_count--;
    }
    lobby->presence_seq++;
    presence_sync_session(lobby, session_idx);

    if (s->room_idx >= 0 && lobby_valid_room(lobby, s->room_idx)) {
        ShRoom *r = &lobby->rooms[s->room_idx];
        if (s->is_spectator) {
            int32_t pos = room_find_spectator(r, session_idx);
            if (pos >= 0) room_spec_ptr(r)[pos].connected = c;
        } else if (s->seat_idx >= 0 && s->seat_idx < r->capacity) {
            ShSeat *st = &r->seats[s->seat_idx];
            if (st->occupied && st->session_idx == session_idx) {
                st->connected = c;
            }
        }
        if (!connected && !r->in_match) {
            grace_schedule(lobby, session_idx, now_ms + lobby->grace_ms);
        }
        r->dirty_gen++;
        lobby_sync_listed(lobby, s->room_idx);
    }
    return SH_LOBBY_OK;
}

/* ---- O(1) Cap Checks ---- */

SH_API ShLobbyErr sh_lobby_check_room_cap(const ShLobby *lobby, uint64_t addr_hash, int32_t leaving_room_idx) {
    if (!lobby) return SH_LOBBY_ERR_BAD_MSG;
    if (lobby->caps.maintenance) return SH_LOBBY_ERR_MAINTENANCE;
    const ShRoom *leaving = lobby_valid_room(lobby, leaving_room_idx) ? &lobby->rooms[leaving_room_idx] : NULL;
    if (lobby->caps.max_rooms > 0u) {
        uint32_t effective = lobby->total_rooms - (leaving ? 1u : 0u);
        if (effective >= lobby->caps.max_rooms) return SH_LOBBY_ERR_LIMIT;
    }
    if (addr_hash != 0u && lobby->caps.max_rooms_per_addr > 0u) {
        const AddrCapSlot *slot = addrmap_find(&lobby->addr_caps, addr_hash);
        uint32_t cur = slot ? slot->rooms : 0u;
        uint32_t dec = (leaving && room_charges_addr(leaving, addr_hash)) ? 1u : 0u;
        if (cur >= dec && (cur - dec) >= lobby->caps.max_rooms_per_addr) {
            return SH_LOBBY_ERR_LIMIT;
        }
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_check_batch_room_cap(const ShLobby *lobby, const uint64_t *addr_hashes, uint32_t count,
                                                const int32_t *leaving_room_idxs, uint32_t leaving_count) {
    if (!lobby) return SH_LOBBY_ERR_BAD_MSG;
    if (lobby->caps.maintenance) return SH_LOBBY_ERR_MAINTENANCE;

    /* Deduplicate leaving rooms */
    int32_t uniq_leave[SH_LOBBY_MAX_SEATS];
    uint32_t uleave_cnt = 0;
    for (uint32_t i = 0; i < leaving_count && uleave_cnt < SH_LOBBY_MAX_SEATS; i++) {
        int32_t ridx = leaving_room_idxs[i];
        if (!lobby_valid_room(lobby, ridx)) continue;
        bool dup = false;
        for (uint32_t j = 0; j < uleave_cnt; j++) {
            if (uniq_leave[j] == ridx) {
                dup = true;
                break;
            }
        }
        if (!dup) uniq_leave[uleave_cnt++] = ridx;
    }

    if (lobby->caps.max_rooms > 0u) {
        uint32_t effective = (lobby->total_rooms >= uleave_cnt) ? (lobby->total_rooms - uleave_cnt) : 0u;
        if (effective >= lobby->caps.max_rooms) return SH_LOBBY_ERR_RATE;
    }
    if (lobby->caps.max_rooms_per_addr > 0u && addr_hashes && count > 0u) {
        uint64_t uniq_addrs[SH_LOBBY_MAX_SEATS];
        uint8_t na = dedup_addrs(addr_hashes, count, uniq_addrs);
        for (uint8_t i = 0; i < na; i++) {
            const AddrCapSlot *slot = addrmap_find(&lobby->addr_caps, uniq_addrs[i]);
            uint32_t cur = slot ? slot->rooms : 0u;
            uint32_t dec = 0;
            for (uint32_t j = 0; j < uleave_cnt; j++) {
                if (room_charges_addr(&lobby->rooms[uniq_leave[j]], uniq_addrs[i])) dec++;
            }
            if (cur >= dec && (cur - dec) >= lobby->caps.max_rooms_per_addr) {
                return SH_LOBBY_ERR_RATE;
            }
        }
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_check_match_cap(const ShLobby *lobby, const uint64_t *addr_hashes, uint32_t count) {
    if (!lobby) return SH_LOBBY_ERR_BAD_MSG;
    if (lobby->caps.maintenance) return SH_LOBBY_ERR_MAINTENANCE;
    if (lobby->caps.max_matches_per_addr == 0u || !addr_hashes || count == 0u) return SH_LOBBY_OK;
    uint64_t uniq[SH_LOBBY_MAX_SEATS];
    uint8_t n = dedup_addrs(addr_hashes, count, uniq);
    for (uint8_t i = 0; i < n; i++) {
        const AddrCapSlot *slot = addrmap_find(&lobby->addr_caps, uniq[i]);
        if (slot && slot->matches >= lobby->caps.max_matches_per_addr) {
            return SH_LOBBY_ERR_LIMIT;
        }
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_check_bot_cap(const ShLobby *lobby, int32_t room_idx) {
    if (!lobby_valid_room(lobby, room_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    if (lobby->caps.max_bots > 0u && lobby->total_bots >= lobby->caps.max_bots) {
        return SH_LOBBY_ERR_LIMIT;
    }
    const ShRoom *r = &lobby->rooms[room_idx];
    if (lobby->caps.max_bots_per_addr > 0u) {
        for (uint8_t i = 0; i < r->charged_addr_count; i++) {
            const AddrCapSlot *slot = addrmap_find(&lobby->addr_caps, r->charged_addrs[i]);
            if (slot && slot->bots >= lobby->caps.max_bots_per_addr) {
                return SH_LOBBY_ERR_LIMIT;
            }
        }
    }
    return SH_LOBBY_OK;
}

SH_API uint32_t sh_lobby_online_count(const ShLobby *lobby) { return lobby ? lobby->online_count : 0u; }
SH_API uint32_t sh_lobby_room_count(const ShLobby *lobby)   { return lobby ? lobby->total_rooms : 0u; }
SH_API uint32_t sh_lobby_bot_count(const ShLobby *lobby)    { return lobby ? lobby->total_bots : 0u; }
SH_API uint32_t sh_lobby_listed_count(const ShLobby *lobby) { return lobby ? lobby->listed_count : 0u; }
SH_API uint64_t sh_lobby_presence_seq(const ShLobby *lobby) { return lobby ? lobby->presence_seq : 0u; }

/* ---- Room Lookup & Mutations ---- */

SH_API int32_t sh_lobby_find_room_by_key(const ShLobby *lobby, uint32_t code_key) {
    if (!lobby || code_key == 0u) return -1;
    int32_t idx = u32map_get(&lobby->code_map, code_key);
    return lobby_valid_room(lobby, idx) ? idx : -1;
}

SH_API int32_t sh_lobby_find_room_by_code(const ShLobby *lobby, const char *code4) {
    uint32_t key = sh_room_code_pack(code4);
    return key ? sh_lobby_find_room_by_key(lobby, key) : -1;
}

SH_API const ShRoom *sh_lobby_get_room(const ShLobby *lobby, int32_t room_idx) {
    if (!lobby_valid_room(lobby, room_idx)) return NULL;
    return &lobby->rooms[room_idx];
}

SH_API const ShSpectator *sh_lobby_room_spectators(const ShRoom *room, uint32_t *out_count) {
    if (!room) {
        if (out_count) *out_count = 0u;
        return NULL;
    }
    if (out_count) *out_count = room->spectator_count;
    return room_spec_cptr(room);
}

static uint32_t lobby_gen_code(ShLobby *lobby) {
    for (int tries = 0; tries < 64; tries++) {
        uint64_t rv = lobby_next_rand(lobby);
        char c[5];
        c[0] = SH_CODE_ALPHABET[rv % SH_CODE_ALPHABET_LEN];
        rv /= SH_CODE_ALPHABET_LEN;
        c[1] = SH_CODE_ALPHABET[rv % SH_CODE_ALPHABET_LEN];
        rv /= SH_CODE_ALPHABET_LEN;
        c[2] = SH_CODE_ALPHABET[rv % SH_CODE_ALPHABET_LEN];
        rv /= SH_CODE_ALPHABET_LEN;
        c[3] = SH_CODE_ALPHABET[rv % SH_CODE_ALPHABET_LEN];
        c[4] = '\0';
        uint32_t k = sh_room_code_pack(c);
        if (k && u32map_get(&lobby->code_map, k) < 0) return k;
    }
    /* Deterministic fallback scan */
    uint32_t start = (uint32_t)(lobby_next_rand(lobby) % 331776u);
    for (uint32_t step = 0; step < 331776u; step++) {
        uint32_t v = (start + step) % 331776u;
        char c[5];
        c[3] = SH_CODE_ALPHABET[v % 24u]; v /= 24u;
        c[2] = SH_CODE_ALPHABET[v % 24u]; v /= 24u;
        c[1] = SH_CODE_ALPHABET[v % 24u]; v /= 24u;
        c[0] = SH_CODE_ALPHABET[v % 24u];
        c[4] = '\0';
        uint32_t k = sh_room_code_pack(c);
        if (k && u32map_get(&lobby->code_map, k) < 0) return k;
    }
    return 0u;
}

static int8_t room_free_seat(const ShRoom *r) {
    for (uint8_t i = 0; i < r->capacity; i++) {
        if (!r->seats[i].occupied) return (int8_t)i;
    }
    return -1;
}

static void room_migrate_host(ShRoom *r) {
    int32_t fallback = -1;
    for (uint8_t i = 0; i < r->capacity; i++) {
        const ShSeat *st = &r->seats[i];
        if (!st->occupied || st->is_bot || st->left) continue;
        if (st->connected) {
            r->host_session_idx = st->session_idx;
            return;
        }
        if (fallback < 0) fallback = st->session_idx;
    }
    r->host_session_idx = fallback;
}

static void room_put_human_seat(ShRoom *r, int8_t seat_idx, int32_t sidx, const ShSession *s) {
    ShSeat *st = &r->seats[seat_idx];
    seat_free_settings(st);
    memset(st, 0, sizeof(ShSeat));
    st->session_idx = sidx;
    st->addr_hash = s->addr_hash;
    sh_strlcpy_safe(st->player_id, sizeof(st->player_id), s->player_id);
    sh_strlcpy_safe(st->name, sizeof(st->name), s->name);
    st->occupied = 1u;
    st->is_bot = 0u;
    st->ready = 0u;
    st->connected = s->connected;
    st->left = 0u;
    st->owner = s->owner;
    st->card = s->card;
    st->loadout_json   = sh_strdup_opt(s->loadout_json);
    st->ops_json       = sh_strdup_opt(s->ops_json);
    st->not_owned_json = sh_strdup_opt(s->not_owned_json);
    st->diy_json       = sh_strdup_opt(s->diy_json);
    st->skins_json     = sh_strdup_opt(s->skins_json);
    sh_strlcpy_safe(st->loadout_cs, sizeof(st->loadout_cs), s->loadout_cs);
    sh_strlcpy_safe(st->not_owned_cs, sizeof(st->not_owned_cs), s->not_owned_cs);
    sh_strlcpy_safe(st->diy_cs, sizeof(st->diy_cs), s->diy_cs);
    r->filled_count++;
    r->active_human_count++;
}

SH_API ShLobbyErr sh_lobby_dispose_room(ShLobby *lobby, int32_t room_idx) {
    if (!lobby_valid_room(lobby, room_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    ShRoom *r = &lobby->rooms[room_idx];
    r->disposed = 1u;
    lobby_sync_listed(lobby, room_idx);

    if (r->in_match) {
        room_apply_match_delta(lobby, r, -1);
        r->in_match = 0u;
        r->match_addr_count = 0u;
    }
    if (r->bot_count > 0u) {
        lobby->total_bots = (lobby->total_bots >= r->bot_count) ? (lobby->total_bots - r->bot_count) : 0u;
    }
    room_apply_cap_delta(lobby, r, -1, -(int32_t)r->bot_count);
    u32map_del(&lobby->code_map, r->code_key);
    if (lobby->total_rooms > 0u) lobby->total_rooms--;

    for (uint8_t i = 0; i < r->capacity; i++) {
        ShSeat *st = &r->seats[i];
        seat_free_settings(st);
        if (!st->occupied || st->is_bot) continue;
        int32_t sidx = st->session_idx;
        if (lobby_valid_session(lobby, sidx) && lobby->sessions[sidx].room_idx == room_idx) {
            grace_clear(lobby, sidx);
            lobby->sessions[sidx].room_idx = -1;
            lobby->sessions[sidx].seat_idx = -1;
            lobby->sessions[sidx].in_match = 0u;
            lobby->sessions[sidx].is_spectator = 0u;
            presence_sync_session(lobby, sidx);
        }
    }
    const ShSpectator *sp = room_spec_cptr(r);
    for (uint32_t i = 0; i < r->spectator_count; i++) {
        int32_t sidx = sp[i].session_idx;
        if (lobby_valid_session(lobby, sidx) && lobby->sessions[sidx].room_idx == room_idx) {
            grace_clear(lobby, sidx);
            lobby->sessions[sidx].room_idx = -1;
            lobby->sessions[sidx].seat_idx = -1;
            lobby->sessions[sidx].in_match = 0u;
            lobby->sessions[sidx].is_spectator = 0u;
            presence_sync_session(lobby, sidx);
        }
    }
    free(r->spec_heap);
    r->spec_heap = NULL;
    free(r->last_result_pub_json);
    r->last_result_pub_json = NULL;
    free(r->last_result_json);
    r->last_result_json = NULL;
    r->result_replay_mask = 0u;
    memset(r->ai_takeover_votes, 0, sizeof(r->ai_takeover_votes));
    r->spectator_count = 0u;
    r->spectator_cap = 0u;
    r->active = 0u;
    r->code_key = 0u;
    r->host_session_idx = -1;
    lobby->room_free[lobby->room_free_cnt++] = room_idx;
    return SH_LOBBY_OK;
}

static int32_t lobby_alloc_room_slot(ShLobby *lobby) {
    if (lobby->room_free_cnt == 0u) {
        uint32_t ncap = lobby->room_cap ? (lobby->room_cap << 1) : 128u;
        if (!lobby_grow_rooms(lobby, ncap)) return -1;
    }
    int32_t idx = lobby->room_free[--lobby->room_free_cnt];
    ShRoom *r = &lobby->rooms[idx];
    memset(r, 0, sizeof(ShRoom));
    r->host_session_idx = -1;
    r->listed_slot = -1;
    for (uint8_t i = 0; i < SH_LOBBY_MAX_SEATS; i++) r->seats[i].session_idx = -1;
    return idx;
}

SH_API int32_t sh_lobby_create_room(ShLobby *lobby, int32_t host_session_idx,
                                    const ShLobbyRoomCreateOpts *opts, int64_t now_ms,
                                    ShLobbyErr *out_err) {
    if (out_err) *out_err = SH_LOBBY_OK;
    if (!lobby_valid_session(lobby, host_session_idx) || !opts) {
        if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
        return -1;
    }
    uint8_t mode = opts->mode;
    uint8_t capacity = opts->capacity ? opts->capacity : (mode == SH_ROOM_SOLO ? 1u : SH_LOBBY_DEFAULT_CAPACITY);
    if (!sh_exp_valid_capacity(mode, capacity) || opts->difficulty >= SH_DIFF_COUNT ||
        !sh_exp_valid_multiplier(opts->enemy_hp_mul_x100) ||
        !sh_exp_valid_multiplier(opts->enemy_atk_mul_x100)) {
        if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
        return -1;
    }
    if (opts->source != SH_SRC_PRIVATE && (opts->exp_flags & SH_EXP_PRIVATE_ONLY_MASK)) {
        if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
        return -1;
    }

    const char *ver_str = (opts->version_str && opts->version_str[0])
                              ? opts->version_str
                              : (lobby->versions ? sh_versions_default_id(lobby->versions)
                                                 : SH_LOBBY_DEFAULT_VERSION);
    if (!sh_version_supported(lobby, ver_str)) {
        if (out_err) *out_err = SH_LOBBY_ERR_VERSION_UNKNOWN;
        return -1;
    }
    uint8_t resolved_diff = lobby->versions
                                ? sh_versions_fallback_diff(lobby->versions, ver_str, mode, opts->difficulty)
                                : opts->difficulty;
    char resolved_mid[SH_MODE_ID_MAX];
    if (lobby->versions) {
        (void)sh_versions_resolve_mode_id(lobby->versions, ver_str, mode, opts->mode_id, resolved_diff,
                                          resolved_mid, sizeof(resolved_mid), &resolved_diff);
    } else if (opts->mode_id && opts->mode_id[0]) {
        sh_strlcpy_safe(resolved_mid, sizeof(resolved_mid), opts->mode_id);
    } else {
        sh_strlcpy_safe(resolved_mid, sizeof(resolved_mid), sh_lobby_mode_id(mode, resolved_diff));
    }

    ShSession *host = &lobby->sessions[host_session_idx];
    int32_t cur_idx = host->room_idx;
    bool leaves_sole = false;
    if (cur_idx >= 0 && lobby_valid_room(lobby, cur_idx)) {
        const ShRoom *cur = &lobby->rooms[cur_idx];
        if (cur->in_match) {
            if (out_err) *out_err = SH_LOBBY_ERR_ROOM_STARTED;
            return -1;
        }
        if (cur->queued) {
            if (out_err) *out_err = SH_LOBBY_ERR_QUEUED;
            return -1;
        }
        leaves_sole = (!host->is_spectator && cur->active_human_count == 1u);
    }

    ShLobbyErr cap_err = sh_lobby_check_room_cap(lobby, host->addr_hash, leaves_sole ? cur_idx : -1);
    if (cap_err != SH_LOBBY_OK) {
        if (out_err) *out_err = cap_err;
        return -1;
    }

    uint32_t code_key = 0u;
    if (opts->fixed_code && opts->fixed_code[0]) {
        code_key = sh_room_code_pack(opts->fixed_code);
        if (!code_key) {
            if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
            return -1;
        }
        int32_t taken = u32map_get(&lobby->code_map, code_key);
        if (taken >= 0 && !(leaves_sole && taken == cur_idx)) {
            if (out_err) *out_err = SH_LOBBY_ERR_ROOM_CODE_TAKEN;
            return -1;
        }
    }

    if (cur_idx >= 0 && lobby_valid_room(lobby, cur_idx)) {
        sh_lobby_leave_room(lobby, host_session_idx, now_ms, NULL);
    }
    if (!code_key) {
        code_key = lobby_gen_code(lobby);
        if (!code_key) {
            if (out_err) *out_err = SH_LOBBY_ERR_OOM;
            return -1;
        }
    }

    int32_t ridx = lobby_alloc_room_slot(lobby);
    if (ridx < 0) {
        if (out_err) *out_err = SH_LOBBY_ERR_OOM;
        return -1;
    }
    if (!u32map_put(&lobby->code_map, code_key, ridx)) {
        lobby->room_free[lobby->room_free_cnt++] = ridx;
        if (out_err) *out_err = SH_LOBBY_ERR_OOM;
        return -1;
    }

    ShRoom *r = &lobby->rooms[ridx];
    r->active = 1u;
    r->code_key = code_key;
    sh_room_code_unpack(code_key, r->code);
    r->mode = mode;
    r->difficulty = resolved_diff;
    r->source = opts->source;
    r->capacity = capacity;
    r->exp_flags = sh_exp_canonicalize(opts->exp_flags, mode, capacity);
    uint16_t flat_hp = norm_mul(opts->enemy_hp_mul_x100);
    r->enemy_hp_plan_len = (opts->enemy_hp_plan_len > 0u)
                               ? sh_exp_canonical_hp_plan(opts->enemy_hp_plan, opts->enemy_hp_plan_len,
                                                          r->enemy_hp_plan, &flat_hp)
                               : 0u;
    r->enemy_hp_mul_x100 = flat_hp;
    r->enemy_atk_mul_x100 = norm_mul(opts->enemy_atk_mul_x100);
    r->version_hash = opts->version_hash;
    sh_strlcpy_safe(r->version_str, sizeof(r->version_str), ver_str);
    sh_strlcpy_safe(r->mode_id, sizeof(r->mode_id), resolved_mid);
    bool timed_solo = lobby->versions ? sh_versions_solo_timed(lobby->versions, ver_str) : false;
    r->solo_unlimited = (mode == SH_ROOM_SOLO && opts->solo_unlimited && timed_solo) ? 1u : 0u;
    r->test = opts->test ? 1u : 0u;
    r->modded = opts->modded ? 1u : 0u;
    r->ai_picks_last = (mode == SH_ROOM_COOP) ? 1u : 0u;
    r->created_at_ms = now_ms;
    r->dirty_gen = 1u;
    r->owner_addr_hash = host->addr_hash;
    if (host->addr_hash != 0u) {
        r->charged_addrs[0] = host->addr_hash;
        r->charged_addr_count = 1u;
    }
    r->host_session_idx = host_session_idx;
    room_put_human_seat(r, 0, host_session_idx, host);
    room_reset_content_states(r);
    host->room_idx = ridx;
    host->seat_idx = 0;
    host->is_spectator = 0u;
    host->in_match = 0u;

    if (opts->listed && room_is_listable(r)) {
        r->listed = 1u;
    }

    lobby->total_rooms++;
    room_apply_cap_delta(lobby, r, +1, 0);
    lobby_sync_listed(lobby, ridx);
    presence_sync_session(lobby, host_session_idx);
    return ridx;
}

SH_API int32_t sh_lobby_create_matchmade_room(ShLobby *lobby, const int32_t *session_idxs, uint32_t count,
                                              const ShLobbyRoomCreateOpts *opts, int64_t now_ms,
                                              ShLobbyErr *out_err) {
    if (out_err) *out_err = SH_LOBBY_OK;
    if (!lobby || !session_idxs || !opts || count == 0u || count > SH_LOBBY_MAX_SEATS) {
        if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
        return -1;
    }
    uint8_t capacity = opts->capacity ? opts->capacity : (uint8_t)count;
    if (!sh_exp_valid_capacity(SH_ROOM_COOP, capacity) || count > capacity ||
        opts->difficulty >= SH_DIFF_COUNT ||
        !sh_exp_valid_multiplier(opts->enemy_hp_mul_x100) ||
        !sh_exp_valid_multiplier(opts->enemy_atk_mul_x100) ||
        (opts->exp_flags & SH_EXP_PRIVATE_ONLY_MASK)) {
        if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
        return -1;
    }

    uint64_t addrs[SH_LOBBY_MAX_SEATS];
    int32_t leaving_rooms[SH_LOBBY_MAX_SEATS];
    uint32_t leaving_cnt = 0;
    for (uint32_t i = 0; i < count; i++) {
        int32_t sidx = session_idxs[i];
        if (!lobby_valid_session(lobby, sidx)) {
            if (out_err) *out_err = SH_LOBBY_ERR_NOT_FOUND;
            return -1;
        }
        for (uint32_t j = 0; j < i; j++) {
            if (session_idxs[j] == sidx) {
                if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
                return -1;
            }
        }
        const ShSession *s = &lobby->sessions[sidx];
        addrs[i] = s->addr_hash;
        if (s->room_idx >= 0 && lobby_valid_room(lobby, s->room_idx)) {
            if (lobby->rooms[s->room_idx].in_match) {
                if (out_err) *out_err = SH_LOBBY_ERR_ROOM_STARTED;
                return -1;
            }
            leaving_rooms[leaving_cnt++] = s->room_idx;
        }
    }

    /* Check batch room & match caps in O(|unique addrs|) */
    ShLobbyErr err = sh_lobby_check_batch_room_cap(lobby, addrs, count, leaving_rooms, leaving_cnt);
    if (err != SH_LOBBY_OK) {
        if (out_err) *out_err = err;
        return -1;
    }
    err = sh_lobby_check_match_cap(lobby, addrs, count);
    if (err != SH_LOBBY_OK) {
        if (out_err) *out_err = err;
        return -1;
    }

    /* Detach all participants from old rooms */
    for (uint32_t i = 0; i < count; i++) {
        int32_t sidx = session_idxs[i];
        if (lobby->sessions[sidx].room_idx >= 0) {
            sh_lobby_leave_room(lobby, sidx, now_ms, NULL);
        }
    }

    uint32_t code_key = lobby_gen_code(lobby);
    if (!code_key) {
        if (out_err) *out_err = SH_LOBBY_ERR_OOM;
        return -1;
    }
    int32_t ridx = lobby_alloc_room_slot(lobby);
    if (ridx < 0 || !u32map_put(&lobby->code_map, code_key, ridx)) {
        if (ridx >= 0) lobby->room_free[lobby->room_free_cnt++] = ridx;
        if (out_err) *out_err = SH_LOBBY_ERR_OOM;
        return -1;
    }

    ShRoom *r = &lobby->rooms[ridx];
    r->active = 1u;
    r->code_key = code_key;
    sh_room_code_unpack(code_key, r->code);
    r->mode = SH_ROOM_COOP;
    r->difficulty = opts->difficulty;
    r->source = SH_SRC_MATCHMAKING;
    r->capacity = capacity;
    r->exp_flags = sh_exp_canonicalize(opts->exp_flags, SH_ROOM_COOP, capacity);
    uint16_t flat_hp = norm_mul(opts->enemy_hp_mul_x100);
    r->enemy_hp_plan_len = (opts->enemy_hp_plan_len > 0u)
                               ? sh_exp_canonical_hp_plan(opts->enemy_hp_plan, opts->enemy_hp_plan_len,
                                                          r->enemy_hp_plan, &flat_hp)
                               : 0u;
    r->enemy_hp_mul_x100 = flat_hp;
    r->enemy_atk_mul_x100 = norm_mul(opts->enemy_atk_mul_x100);
    r->version_hash = opts->version_hash;
    if (opts->version_str && opts->version_str[0]) {
        sh_strlcpy_safe(r->version_str, sizeof(r->version_str), opts->version_str);
    } else {
        sh_strlcpy_safe(r->version_str, sizeof(r->version_str), SH_LOBBY_DEFAULT_VERSION);
    }
    sh_strlcpy_safe(r->mode_id, sizeof(r->mode_id), sh_lobby_mode_id(SH_ROOM_COOP, opts->difficulty));
    r->ai_picks_last = 1u;
    r->created_at_ms = now_ms;
    r->dirty_gen = 1u;
    r->host_session_idx = session_idxs[0];
    r->owner_addr_hash = lobby->sessions[session_idxs[0]].addr_hash;
    r->charged_addr_count = dedup_addrs(addrs, count, r->charged_addrs);

    for (uint32_t i = 0; i < count; i++) {
        int32_t sidx = session_idxs[i];
        ShSession *s = &lobby->sessions[sidx];
        room_put_human_seat(r, (int8_t)i, sidx, s);
        s->room_idx = ridx;
        s->seat_idx = (int8_t)i;
        s->is_spectator = 0u;
        s->in_match = 0u;
        presence_sync_session(lobby, sidx);
    }

    lobby->total_rooms++;
    room_apply_cap_delta(lobby, r, +1, 0);
    return ridx;
}

SH_API ShLobbyErr sh_lobby_join_room(ShLobby *lobby, int32_t session_idx, uint32_t code_key, int64_t now_ms) {
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    int32_t ridx = sh_lobby_find_room_by_key(lobby, code_key);
    if (ridx < 0) return SH_LOBBY_ERR_NOT_FOUND;
    ShRoom *r = &lobby->rooms[ridx];
    ShSession *s = &lobby->sessions[session_idx];

    if (s->room_idx == ridx && !s->is_spectator) return SH_LOBBY_OK;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;
    int8_t free_st = room_free_seat(r);
    if (free_st < 0) return SH_LOBBY_ERR_ROOM_FULL;

    if (s->room_idx == ridx && s->is_spectator) {
        room_erase_spectator(r, session_idx);
    } else if (s->room_idx >= 0 && lobby_valid_room(lobby, s->room_idx)) {
        if (lobby->rooms[s->room_idx].in_match) return SH_LOBBY_ERR_ROOM_STARTED;
        if (lobby->rooms[s->room_idx].queued) return SH_LOBBY_ERR_QUEUED;
        sh_lobby_leave_room(lobby, session_idx, now_ms, NULL);
    }

    room_put_human_seat(r, free_st, session_idx, s);
    r->seats[free_st].content_state = room_needs_content(r) ? 1u : 0u;
    s->room_idx = ridx;
    s->seat_idx = free_st;
    s->is_spectator = 0u;
    s->in_match = 0u;
    s->last_seen_ms = now_ms;
    if (r->version_vote_active) {
        r->version_vote_active = 0u;
        r->version_vote_voided = 1u;
    }
    r->dirty_gen++;
    lobby_sync_listed(lobby, ridx);
    presence_sync_session(lobby, session_idx);
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_leave_room(ShLobby *lobby, int32_t session_idx, int64_t now_ms, bool *out_disposed) {
    (void)now_ms;
    if (out_disposed) *out_disposed = false;
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    ShSession *s = &lobby->sessions[session_idx];
    if (s->room_idx < 0 || !lobby_valid_room(lobby, s->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;

    int32_t ridx = s->room_idx;
    ShRoom *r = &lobby->rooms[ridx];
    grace_clear(lobby, session_idx);

    if (s->is_spectator) {
        room_erase_spectator(r, session_idx);
        s->room_idx = -1;
        s->seat_idx = -1;
        s->is_spectator = 0u;
        s->in_match = 0u;
        r->dirty_gen++;
        presence_sync_session(lobby, session_idx);
        return SH_LOBBY_OK;
    }

    int8_t st_idx = s->seat_idx;
    if (st_idx >= 0 && st_idx < r->capacity) {
        ShSeat *st = &r->seats[st_idx];
        if (st->occupied && !st->is_bot && st->session_idx == session_idx) {
            if (!st->left) {
                if (r->active_human_count > 0u) r->active_human_count--;
            }
            if (r->in_match) {
                st->left = 1u;
                st->connected = 0u;
                st->ready = 0u;
            } else {
                memset(st, 0, sizeof(ShSeat));
                st->session_idx = -1;
                if (r->filled_count > 0u) r->filled_count--;
            }
        }
    }

    s->room_idx = -1;
    s->seat_idx = -1;
    s->is_spectator = 0u;
    s->in_match = 0u;
    presence_sync_session(lobby, session_idx);

    if (r->host_session_idx == session_idx) {
        room_migrate_host(r);
    }
    if (r->active_human_count == 0u) {
        sh_lobby_dispose_room(lobby, ridx);
        if (out_disposed) *out_disposed = true;
        return SH_LOBBY_OK;
    }
    if (r->version_vote_active) {
        r->version_vote_active = 0u;
        r->version_vote_voided = 1u;
    }
    r->dirty_gen++;
    lobby_sync_listed(lobby, ridx);
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_ready(ShLobby *lobby, int32_t session_idx, bool ready) {
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *s = &lobby->sessions[session_idx];
    if (s->room_idx < 0 || !lobby_valid_room(lobby, s->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    if (s->is_spectator) return SH_LOBBY_ERR_SPECTATOR;
    ShRoom *r = &lobby->rooms[s->room_idx];
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;
    if (s->seat_idx < 0 || s->seat_idx >= r->capacity) return SH_LOBBY_ERR_NOT_IN_ROOM;
    ShSeat *st = &r->seats[s->seat_idx];
    uint8_t rv = ready ? 1u : 0u;
    if (st->ready != rv) {
        st->ready = rv;
        r->dirty_gen++;
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_add_bot(ShLobby *lobby, int32_t host_session_idx, const char *bot_name,
                                   const char *band_id, int8_t *out_seat) {
    if (out_seat) *out_seat = -1;
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    int32_t ridx = host->room_idx;
    ShRoom *r = &lobby->rooms[ridx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->mode != SH_ROOM_COOP) return SH_LOBBY_ERR_BAD_MSG;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;
    int8_t free_st = room_free_seat(r);
    if (free_st < 0) return SH_LOBBY_ERR_ROOM_FULL;
    ShLobbyErr berr = sh_lobby_check_bot_cap(lobby, ridx);
    if (berr != SH_LOBBY_OK) return berr;

    ShSeat *st = &r->seats[free_st];
    memset(st, 0, sizeof(ShSeat));
    st->session_idx = -1;
    snprintf(st->player_id, sizeof(st->player_id), "bot_%u_%d", (unsigned)r->code_key, (int)free_st);
    sh_strlcpy_safe(st->name, sizeof(st->name), (bot_name && bot_name[0]) ? bot_name : "AI");
    if (band_id && band_id[0]) sh_strlcpy_safe(st->band_id, sizeof(st->band_id), band_id);
    st->occupied = 1u;
    st->is_bot = 1u;
    st->ready = 1u;
    st->connected = 1u;
    r->filled_count++;
    r->bot_count++;
    lobby->total_bots++;
    room_apply_cap_delta(lobby, r, 0, +1);
    r->dirty_gen++;
    lobby_sync_listed(lobby, ridx);
    if (out_seat) *out_seat = free_st;
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_remove_bot(ShLobby *lobby, int32_t host_session_idx, int8_t seat_idx) {
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    int32_t ridx = host->room_idx;
    ShRoom *r = &lobby->rooms[ridx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;
    if (seat_idx < 0 || seat_idx >= r->capacity) return SH_LOBBY_ERR_BAD_TARGET;
    ShSeat *st = &r->seats[seat_idx];
    if (!st->occupied || !st->is_bot) return SH_LOBBY_ERR_BAD_TARGET;

    memset(st, 0, sizeof(ShSeat));
    st->session_idx = -1;
    if (r->filled_count > 0u) r->filled_count--;
    if (r->bot_count > 0u) r->bot_count--;
    if (lobby->total_bots > 0u) lobby->total_bots--;
    room_apply_cap_delta(lobby, r, 0, -1);
    r->dirty_gen++;
    lobby_sync_listed(lobby, ridx);
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_experimental_ex(ShLobby *lobby, int32_t host_session_idx,
                                               uint32_t exp_flags, uint8_t new_capacity,
                                               uint16_t enemy_hp_mul_x100, uint16_t enemy_atk_mul_x100,
                                               const ShEnemyHpSeg *hp_plan, uint8_t hp_plan_len) {
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    int32_t ridx = host->room_idx;
    ShRoom *r = &lobby->rooms[ridx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;

    uint8_t cap = new_capacity ? new_capacity : r->capacity;
    if (!sh_exp_valid_capacity(r->mode, cap) ||
        !sh_exp_valid_multiplier(enemy_hp_mul_x100) ||
        !sh_exp_valid_multiplier(enemy_atk_mul_x100) ||
        !sh_exp_valid_hp_plan(hp_plan, hp_plan_len)) {
        return SH_LOBBY_ERR_BAD_MSG;
    }
    if (r->source != SH_SRC_PRIVATE) {
        if (cap != r->capacity || (exp_flags & SH_EXP_PRIVATE_ONLY_MASK)) {
            return SH_LOBBY_ERR_BAD_MSG;
        }
    }
    /* Reject shrinking capacity if ANY seat >= new_capacity is occupied (human or bot). */
    for (uint8_t i = cap; i < SH_LOBBY_MAX_SEATS; i++) {
        if (r->seats[i].occupied) return SH_LOBBY_ERR_ROOM_FULL;
    }

    uint32_t cf = sh_exp_canonicalize(exp_flags, r->mode, cap);
    uint16_t hp = norm_mul(enemy_hp_mul_x100);
    ShEnemyHpSeg cplan[SH_MAX_HP_PLAN_SEGS];
    memset(cplan, 0, sizeof(cplan));
    uint8_t clen = (hp_plan && hp_plan_len > 0u)
                       ? sh_exp_canonical_hp_plan(hp_plan, hp_plan_len, cplan, &hp)
                       : 0u;
    uint16_t atk = norm_mul(enemy_atk_mul_x100);
    bool plan_changed = (r->enemy_hp_plan_len != clen) ||
                        (clen > 0u && memcmp(r->enemy_hp_plan, cplan, clen * sizeof(ShEnemyHpSeg)) != 0);
    if (r->exp_flags != cf || r->capacity != cap ||
        r->enemy_hp_mul_x100 != hp || r->enemy_atk_mul_x100 != atk || plan_changed) {
        r->exp_flags = cf;
        r->capacity = cap;
        r->enemy_hp_mul_x100 = hp;
        r->enemy_atk_mul_x100 = atk;
        r->enemy_hp_plan_len = clen;
        if (clen > 0u) memcpy(r->enemy_hp_plan, cplan, clen * sizeof(ShEnemyHpSeg));
        if (!room_is_listable(r)) r->listed = 0u;
        /* Un-ready all non-host active humans */
        for (uint8_t i = 0; i < r->capacity; i++) {
            ShSeat *st = &r->seats[i];
            if (st->occupied && !st->is_bot && !st->left && st->session_idx != r->host_session_idx) {
                st->ready = 0u;
            }
        }
        r->dirty_gen++;
        lobby_sync_listed(lobby, ridx);
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_experimental(ShLobby *lobby, int32_t host_session_idx,
                                            uint32_t exp_flags, uint8_t new_capacity,
                                            uint16_t enemy_hp_mul_x100, uint16_t enemy_atk_mul_x100) {
    return sh_lobby_set_experimental_ex(lobby, host_session_idx, exp_flags, new_capacity,
                                        enemy_hp_mul_x100, enemy_atk_mul_x100, NULL, 0u);
}

SH_API ShLobbyErr sh_lobby_set_listed(ShLobby *lobby, int32_t host_session_idx, bool listed) {
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    int32_t ridx = host->room_idx;
    ShRoom *r = &lobby->rooms[ridx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;
    if (listed && !room_is_listable(r)) return SH_LOBBY_ERR_BAD_TARGET;
    uint8_t lv = listed ? 1u : 0u;
    if (r->listed != lv) {
        r->listed = lv;
        r->dirty_gen++;
        lobby_sync_listed(lobby, ridx);
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_queued(ShLobby *lobby, int32_t room_idx, bool queued) {
    if (!lobby_valid_room(lobby, room_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    ShRoom *r = &lobby->rooms[room_idx];
    uint8_t qv = queued ? 1u : 0u;
    if (r->queued != qv) {
        r->queued = qv;
        r->dirty_gen++;
        lobby_sync_listed(lobby, room_idx);
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_manual_pending(ShLobby *lobby, int32_t room_idx, bool manual_pending) {
    if (!lobby_valid_room(lobby, room_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    ShRoom *r = &lobby->rooms[room_idx];
    uint8_t mv = manual_pending ? 1u : 0u;
    if (r->manual_pending != mv) {
        r->manual_pending = mv;
        r->dirty_gen++;
        lobby_sync_listed(lobby, room_idx);
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_start_match(ShLobby *lobby, int32_t room_idx, int64_t now_ms) {
    (void)now_ms;
    if (!lobby_valid_room(lobby, room_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    ShRoom *r = &lobby->rooms[room_idx];
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->version_vote_active) return SH_LOBBY_ERR_VERSION_VOTE;
    free(r->last_result_pub_json); r->last_result_pub_json = NULL;
    free(r->last_result_json);     r->last_result_json = NULL;
    r->result_replay_mask = 0u;
    memset(r->ai_takeover_votes, 0, sizeof(r->ai_takeover_votes));
    if (room_needs_content(r)) {
        for (uint8_t i = 0; i < r->capacity; i++) {
            const ShSeat *st = &r->seats[i];
            if (!st->occupied || st->is_bot || st->left) continue;
            if (st->content_state != 0u) return SH_LOBBY_ERR_CONTENT_NOT_READY;
        }
    }

    /* Collect distinct non-zero addresses to charge for this match */
    uint64_t addrs[SH_LOBBY_MAX_SEATS] = { 0 };
    uint32_t cnt = 0;
    if (r->source == SH_SRC_MATCHMAKING) {
        for (uint8_t i = 0; i < r->capacity; i++) {
            if (r->seats[i].occupied && !r->seats[i].is_bot && !r->seats[i].left) {
                addrs[cnt++] = r->seats[i].addr_hash;
            }
        }
    } else if (r->host_session_idx >= 0 && lobby_valid_session(lobby, r->host_session_idx)) {
        addrs[cnt++] = lobby->sessions[r->host_session_idx].addr_hash;
    }

    ShLobbyErr err = sh_lobby_check_match_cap(lobby, addrs, cnt);
    if (err != SH_LOBBY_OK) return err;

    r->in_match = 1u;
    r->match_no++;
    r->version_vote_active = 0u;
    r->likes_active = 0u;
    r->likes_player_count = 0u;
    r->match_addr_count = dedup_addrs(addrs, cnt, r->match_addrs);
    room_apply_match_delta(lobby, r, +1);

    for (uint8_t i = 0; i < r->capacity; i++) {
        ShSeat *st = &r->seats[i];
        if (!st->occupied || st->is_bot) continue;
        int32_t sidx = st->session_idx;
        if (lobby_valid_session(lobby, sidx) && lobby->sessions[sidx].room_idx == room_idx) {
            grace_clear(lobby, sidx);
            lobby->sessions[sidx].in_match = 1u;
            presence_sync_session(lobby, sidx);
        }
    }
    const ShSpectator *sp = room_spec_cptr(r);
    for (uint32_t i = 0; i < r->spectator_count; i++) {
        int32_t sidx = sp[i].session_idx;
        if (lobby_valid_session(lobby, sidx) && lobby->sessions[sidx].room_idx == room_idx) {
            grace_clear(lobby, sidx);
            lobby->sessions[sidx].in_match = 1u;
            presence_sync_session(lobby, sidx);
        }
    }
    r->dirty_gen++;
    lobby_sync_listed(lobby, room_idx);
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_end_match(ShLobby *lobby, int32_t room_idx, int64_t now_ms) {
    if (!lobby_valid_room(lobby, room_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    ShRoom *r = &lobby->rooms[room_idx];
    if (!r->in_match) return SH_LOBBY_OK;

    room_apply_match_delta(lobby, r, -1);
    r->match_addr_count = 0u;
    r->in_match = 0u;

    /* Snapshot non-departed human participants for post-match room.like (>= 2 humans) */
    r->likes_player_count = 0u;
    memset(r->likes_counts, 0, sizeof(r->likes_counts));
    memset(r->likes_given_mask, 0, sizeof(r->likes_given_mask));
    for (uint8_t i = 0; i < r->capacity && r->likes_player_count < SH_LOBBY_MAX_SEATS; i++) {
        const ShSeat *st = &r->seats[i];
        if (st->occupied && !st->is_bot && !st->left && st->player_id[0] != '\0') {
            sh_strlcpy_safe(r->likes_players[r->likes_player_count],
                            sizeof(r->likes_players[0]), st->player_id);
            r->likes_player_count++;
        }
    }
    r->likes_active = (r->likes_player_count >= 2u) ? 1u : 0u;

    /* Free any seats marked `left` during the match; reset ready & reschedule grace for disconnected humans */
    for (uint8_t i = 0; i < r->capacity; i++) {
        ShSeat *st = &r->seats[i];
        if (!st->occupied || st->is_bot) continue;
        if (st->left) {
            seat_free_settings(st);
            memset(st, 0, sizeof(ShSeat));
            st->session_idx = -1;
            if (r->filled_count > 0u) r->filled_count--;
            continue;
        }
        st->ready = 0u;
        int32_t sidx = st->session_idx;
        if (lobby_valid_session(lobby, sidx) && lobby->sessions[sidx].room_idx == room_idx) {
            lobby->sessions[sidx].in_match = 0u;
            presence_sync_session(lobby, sidx);
            if (!lobby->sessions[sidx].connected) {
                grace_schedule(lobby, sidx, now_ms + lobby->grace_ms);
            }
        }
    }
    const ShSpectator *sp = room_spec_cptr(r);
    for (uint32_t i = 0; i < r->spectator_count; i++) {
        int32_t sidx = sp[i].session_idx;
        if (lobby_valid_session(lobby, sidx) && lobby->sessions[sidx].room_idx == room_idx) {
            lobby->sessions[sidx].in_match = 0u;
            presence_sync_session(lobby, sidx);
            if (!lobby->sessions[sidx].connected) {
                grace_schedule(lobby, sidx, now_ms + lobby->grace_ms);
            }
        }
    }
    if (r->active_human_count == 0u) {
        sh_lobby_dispose_room(lobby, room_idx);
        return SH_LOBBY_OK;
    }
    r->dirty_gen++;
    lobby_sync_listed(lobby, room_idx);
    return SH_LOBBY_OK;
}

SH_API uint32_t sh_lobby_max_spectators(const ShLobby *lobby) {
    if (!lobby) return 0u;
    uint32_t ms = (uint32_t)lobby->caps.max_spectators;
    if (ms >= 1u && ms <= SH_LOBBY_SPECTATORS_CAP) return ms;
    return 0u; /* 0 = unlimited default (matches fork MAX_SPECTATORS = 0); 1..8 enforces cap */
}

SH_API ShLobbyErr sh_lobby_spectate(ShLobby *lobby, int32_t session_idx, uint32_t code_key) {
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    int32_t ridx = sh_lobby_find_room_by_key(lobby, code_key);
    if (ridx < 0) return SH_LOBBY_ERR_NOT_FOUND;
    ShRoom *r = &lobby->rooms[ridx];
    ShSession *s = &lobby->sessions[session_idx];

    if (s->room_idx == ridx) {
        if (!s->is_spectator) return sh_lobby_become_spectator(lobby, session_idx);
        return SH_LOBBY_OK;
    }
    if (r->mode == SH_ROOM_SOLO) return SH_LOBBY_ERR_ROOM_FULL;
    {
        uint32_t max_spec = sh_lobby_max_spectators(lobby);
        if (max_spec > 0u && r->spectator_count >= max_spec) return SH_LOBBY_ERR_ROOM_FULL;
    }
    if (s->room_idx >= 0 && lobby_valid_room(lobby, s->room_idx)) {
        if (lobby->rooms[s->room_idx].in_match) return SH_LOBBY_ERR_ROOM_STARTED;
        if (lobby->rooms[s->room_idx].queued) return SH_LOBBY_ERR_QUEUED;
        sh_lobby_leave_room(lobby, session_idx, s->last_seen_ms, NULL);
    }

    ShSpectator sp;
    memset(&sp, 0, sizeof(sp));
    sp.session_idx = session_idx;
    sh_strlcpy_safe(sp.player_id, sizeof(sp.player_id), s->player_id);
    sh_strlcpy_safe(sp.name, sizeof(sp.name), s->name);
    sp.connected = s->connected;
    sp.owner = s->owner;
    sp.content_state = room_needs_content(r) ? 1u : 0u;
    if (!room_push_spectator(r, &sp)) return SH_LOBBY_ERR_OOM;

    s->room_idx = ridx;
    s->seat_idx = -1;
    s->is_spectator = 1u;
    s->in_match = r->in_match;
    r->dirty_gen++;
    presence_sync_session(lobby, session_idx);
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_become_spectator(ShLobby *lobby, int32_t session_idx) {
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    ShSession *s = &lobby->sessions[session_idx];
    if (s->room_idx < 0 || !lobby_valid_room(lobby, s->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    if (s->is_spectator) return SH_LOBBY_OK;
    int32_t ridx = s->room_idx;
    ShRoom *r = &lobby->rooms[ridx];
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;
    if (r->mode == SH_ROOM_SOLO) return SH_LOBBY_ERR_ROOM_FULL;
    {
        uint32_t max_spec = sh_lobby_max_spectators(lobby);
        if (max_spec > 0u && r->spectator_count >= max_spec) return SH_LOBBY_ERR_ROOM_FULL;
    }
    if (s->seat_idx < 0 || s->seat_idx >= r->capacity) return SH_LOBBY_ERR_NOT_IN_ROOM;

    /* At least one other CONNECTED active human must stay seated */
    bool has_other_connected = false;
    for (uint8_t i = 0; i < r->capacity; i++) {
        const ShSeat *st = &r->seats[i];
        if (st->occupied && !st->is_bot && !st->left && st->connected && st->session_idx != session_idx) {
            has_other_connected = true;
            break;
        }
    }
    if (!has_other_connected) return SH_LOBBY_ERR_NOT_READY;

    ShSpectator sp;
    memset(&sp, 0, sizeof(sp));
    sp.session_idx = session_idx;
    sh_strlcpy_safe(sp.player_id, sizeof(sp.player_id), s->player_id);
    sh_strlcpy_safe(sp.name, sizeof(sp.name), s->name);
    sp.connected = s->connected;
    sp.owner = s->owner;
    sp.content_state = room_needs_content(r) ? 1u : 0u;
    if (!room_push_spectator(r, &sp)) return SH_LOBBY_ERR_OOM;

    grace_clear(lobby, session_idx);
    memset(&r->seats[s->seat_idx], 0, sizeof(ShSeat));
    r->seats[s->seat_idx].session_idx = -1;
    if (r->filled_count > 0u) r->filled_count--;
    if (r->active_human_count > 0u) r->active_human_count--;

    s->seat_idx = -1;
    s->is_spectator = 1u;
    if (r->host_session_idx == session_idx) {
        room_migrate_host(r);
    }
    r->version_vote_active = 0u;
    r->dirty_gen++;
    lobby_sync_listed(lobby, ridx);
    return SH_LOBBY_OK;
}

static void room_unready_non_host(ShRoom *r) {
    for (uint8_t i = 0; i < r->capacity; i++) {
        ShSeat *st = &r->seats[i];
        if (st->occupied && !st->is_bot && !st->left && st->session_idx != r->host_session_idx) {
            st->ready = 0u;
        }
    }
}

SH_API ShLobbyErr sh_lobby_set_difficulty(ShLobby *lobby, int32_t host_session_idx, uint8_t difficulty) {
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    int32_t ridx = host->room_idx;
    ShRoom *r = &lobby->rooms[ridx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;
    if (difficulty >= SH_DIFF_COUNT) return SH_LOBBY_ERR_BAD_TARGET;
    const char *ver_str = r->version_str[0] ? r->version_str : SH_LOBBY_DEFAULT_VERSION;
    if (lobby->versions && !sh_versions_offers_diff(lobby->versions, ver_str, r->mode, difficulty)) {
        return SH_LOBBY_ERR_BAD_TARGET;
    }

    char new_mid[SH_MODE_ID_MAX];
    uint8_t resolved_diff = difficulty;
    if (lobby->versions) {
        (void)sh_versions_resolve_mode_id(lobby->versions, ver_str, r->mode, NULL, difficulty,
                                          new_mid, sizeof(new_mid), &resolved_diff);
    } else {
        sh_strlcpy_safe(new_mid, sizeof(new_mid), sh_lobby_mode_id(r->mode, difficulty));
    }
    if (r->difficulty != resolved_diff || strcmp(r->mode_id, new_mid) != 0) {
        r->difficulty = resolved_diff;
        sh_strlcpy_safe(r->mode_id, sizeof(r->mode_id), new_mid);
        room_unready_non_host(r);
        r->dirty_gen++;
        lobby_sync_listed(lobby, ridx);
    }
    return SH_LOBBY_OK;
}

static ShLobbyErr room_switch_mode_internal(ShLobby *lobby, int32_t ridx, uint8_t new_mode) {
    ShRoom *r = &lobby->rooms[ridx];
    if (new_mode != SH_ROOM_SOLO && new_mode != SH_ROOM_COOP) return SH_LOBBY_ERR_BAD_MSG;
    if (r->mode == new_mode) return SH_LOBBY_OK;

    if (new_mode == SH_ROOM_SOLO) {
        if (r->active_human_count > 1u) return SH_LOBBY_ERR_ROOM_FULL;
        /* Remove any bots before shrinking to solo capacity 1 */
        uint32_t removed_bots = 0u;
        for (uint8_t i = 0; i < r->capacity; i++) {
            if (r->seats[i].occupied && r->seats[i].is_bot) {
                memset(&r->seats[i], 0, sizeof(ShSeat));
                r->seats[i].session_idx = -1;
                if (r->filled_count > 0u) r->filled_count--;
                if (r->bot_count > 0u) r->bot_count--;
                if (lobby->total_bots > 0u) lobby->total_bots--;
                removed_bots++;
            }
        }
        if (removed_bots > 0u) {
            room_apply_cap_delta(lobby, r, 0, -(int32_t)removed_bots);
        }
        /* Compact sole remaining human into seat 0 if needed */
        if (!r->seats[0].occupied) {
            for (uint8_t i = 1; i < r->capacity; i++) {
                if (r->seats[i].occupied && !r->seats[i].is_bot) {
                    r->seats[0] = r->seats[i];
                    memset(&r->seats[i], 0, sizeof(ShSeat));
                    r->seats[i].session_idx = -1;
                    int32_t sidx = r->seats[0].session_idx;
                    if (lobby_valid_session(lobby, sidx)) {
                        lobby->sessions[sidx].seat_idx = 0;
                    }
                    break;
                }
            }
        }
        r->mode = SH_ROOM_SOLO;
        r->capacity = 1u;
        r->ai_picks_last = 0u;
        r->ai_takeover = 0u;
        r->listed = 0u;
    } else {
        r->mode = SH_ROOM_COOP;
        r->capacity = SH_LOBBY_DEFAULT_CAPACITY;
        r->ai_picks_last = 1u;
        r->solo_unlimited = 0u;
    }

    r->exp_flags = sh_exp_canonicalize(r->exp_flags, r->mode, r->capacity);
    {
        const char *ver_str = r->version_str[0] ? r->version_str : SH_LOBBY_DEFAULT_VERSION;
        if (lobby->versions) {
            r->difficulty = sh_versions_fallback_diff(lobby->versions, ver_str, r->mode, r->difficulty);
            (void)sh_versions_resolve_mode_id(lobby->versions, ver_str, r->mode, NULL, r->difficulty,
                                              r->mode_id, sizeof(r->mode_id), &r->difficulty);
        } else {
            sh_strlcpy_safe(r->mode_id, sizeof(r->mode_id), sh_lobby_mode_id(r->mode, r->difficulty));
        }
    }
    room_unready_non_host(r);
    r->dirty_gen++;
    lobby_sync_listed(lobby, ridx);
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_mode(ShLobby *lobby, int32_t host_session_idx, uint8_t new_mode) {
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    int32_t ridx = host->room_idx;
    ShRoom *r = &lobby->rooms[ridx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;
    if (r->version_vote_active) return SH_LOBBY_ERR_VERSION_VOTE;
    free(r->last_result_pub_json); r->last_result_pub_json = NULL;
    free(r->last_result_json);     r->last_result_json = NULL;
    r->result_replay_mask = 0u;
    memset(r->ai_takeover_votes, 0, sizeof(r->ai_takeover_votes));
    return room_switch_mode_internal(lobby, ridx, new_mode);
}

SH_API ShLobbyErr sh_lobby_set_mode_id(ShLobby *lobby, int32_t host_session_idx, const char *mode_id) {
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    int32_t ridx = host->room_idx;
    ShRoom *r = &lobby->rooms[ridx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;
    if (r->version_vote_active) return SH_LOBBY_ERR_VERSION_VOTE;
    free(r->last_result_pub_json); r->last_result_pub_json = NULL;
    free(r->last_result_json);     r->last_result_json = NULL;
    r->result_replay_mask = 0u;
    memset(r->ai_takeover_votes, 0, sizeof(r->ai_takeover_votes));

    const char *ver_str = r->version_str[0] ? r->version_str : SH_LOBBY_DEFAULT_VERSION;
    uint8_t target_mode = r->mode;
    uint8_t target_diff = r->difficulty;
    char resolved_mid[SH_MODE_ID_MAX];
    if (lobby->versions && mode_id && mode_id[0]) {
        bool is_single = (strncmp(mode_id, "mode_single_", 12) == 0);
        bool is_multi  = (strncmp(mode_id, "mode_multi_", 11) == 0);
        if (!is_single && !is_multi) return SH_LOBBY_ERR_BAD_TARGET;
        target_mode = is_single ? SH_ROOM_SOLO : SH_ROOM_COOP;
        /* Verify mode_id exists in this version's modes for target_mode */
        const ShVersionEntry *ve = sh_versions_find(lobby->versions, ver_str);
        bool found = false;
        if (ve) {
            uint8_t want_multi = (target_mode == SH_ROOM_COOP) ? 1u : 0u;
            for (uint32_t i = 0; i < ve->mode_count; i++) {
                if (ve->modes[i].is_multi == want_multi && strcmp(ve->modes[i].id, mode_id) == 0) {
                    found = true;
                    target_diff = (ve->modes[i].difficulty < SH_DIFF_COUNT) ? ve->modes[i].difficulty : SH_DIFF_FUNNY;
                    break;
                }
            }
        }
        if (!found) return SH_LOBBY_ERR_BAD_TARGET;
        sh_strlcpy_safe(resolved_mid, sizeof(resolved_mid), mode_id);
    } else {
        if (!sh_parse_mode_id(mode_id, &target_mode, &target_diff)) {
            return SH_LOBBY_ERR_BAD_TARGET;
        }
        sh_strlcpy_safe(resolved_mid, sizeof(resolved_mid), sh_lobby_mode_id(target_mode, target_diff));
    }
    if (target_mode != r->mode) {
        ShLobbyErr merr = room_switch_mode_internal(lobby, ridx, target_mode);
        if (merr != SH_LOBBY_OK) return merr;
    }
    if (r->difficulty != target_diff || strcmp(r->mode_id, resolved_mid) != 0) {
        r->difficulty = target_diff;
        sh_strlcpy_safe(r->mode_id, sizeof(r->mode_id), resolved_mid);
        room_unready_non_host(r);
        r->dirty_gen++;
        lobby_sync_listed(lobby, ridx);
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_solo_unlimited(ShLobby *lobby, int32_t host_session_idx, bool on) {
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    if (host->is_spectator) return SH_LOBBY_ERR_SPECTATOR;
    ShRoom *r = &lobby->rooms[host->room_idx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->mode != SH_ROOM_SOLO) return SH_LOBBY_ERR_BAD_TARGET;
    uint8_t nv = on ? 1u : 0u;
    if (r->solo_unlimited != nv) {
        r->solo_unlimited = nv;
        r->dirty_gen++;
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_bot_band(ShLobby *lobby, int32_t host_session_idx, int8_t seat_idx, const char *band_id) {
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    ShRoom *r = &lobby->rooms[host->room_idx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;
    if (r->mode != SH_ROOM_COOP) return SH_LOBBY_ERR_BAD_TARGET;
    if (seat_idx < 0 || seat_idx >= r->capacity) return SH_LOBBY_ERR_BAD_TARGET;
    ShSeat *target = &r->seats[seat_idx];
    if (!target->occupied || !target->is_bot) return SH_LOBBY_ERR_BAD_TARGET;

    const char *want = (band_id && band_id[0] != '\0') ? band_id : "";
    if (want[0] != '\0') {
        for (uint8_t i = 0; i < r->capacity; i++) {
            if ((int8_t)i == seat_idx) continue;
            if (r->seats[i].occupied && r->seats[i].is_bot &&
                strcmp(r->seats[i].band_id, want) == 0) {
                return SH_LOBBY_ERR_BAD_TARGET;
            }
        }
    }
    if (strcmp(target->band_id, want) != 0) {
        sh_strlcpy_safe(target->band_id, sizeof(target->band_id), want);
        room_unready_non_host(r);
        r->dirty_gen++;
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_ai_picks_last(ShLobby *lobby, int32_t host_session_idx, bool on) {
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    ShRoom *r = &lobby->rooms[host->room_idx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;
    if (r->mode != SH_ROOM_COOP) return SH_LOBBY_ERR_BAD_TARGET;
    uint8_t nv = on ? 1u : 0u;
    if (r->ai_picks_last != nv) {
        r->ai_picks_last = nv;
        room_unready_non_host(r);
        r->dirty_gen++;
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_ai_takeover(ShLobby *lobby, int32_t host_session_idx, bool on) {
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    ShRoom *r = &lobby->rooms[host->room_idx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->mode != SH_ROOM_COOP || (on && r->modded)) return SH_LOBBY_ERR_BAD_TARGET;
    uint8_t nv = on ? 1u : 0u;
    if (r->ai_takeover != nv) {
        r->ai_takeover = nv;
        room_unready_non_host(r);
        r->dirty_gen++;
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_rebind_ai_seat(ShLobby *lobby, int32_t room_idx,
                                          int32_t applicant_session_idx, const char *bot_pid,
                                          int8_t *out_seat_idx) {
    if (out_seat_idx) *out_seat_idx = -1;
    if (!lobby_valid_room(lobby, room_idx) || !lobby_valid_session(lobby, applicant_session_idx) ||
        !bot_pid || !bot_pid[0]) return SH_LOBBY_ERR_BAD_TARGET;
    ShRoom *r = &lobby->rooms[room_idx];
    ShSession *s = &lobby->sessions[applicant_session_idx];
    if (s->room_idx != room_idx || !s->is_spectator) return SH_LOBBY_ERR_BAD_TARGET;
    int8_t bot_slot = -1;
    for (uint8_t i = 0u; i < r->capacity && i < SH_LOBBY_MAX_SEATS; i++) {
        if (r->seats[i].occupied && r->seats[i].is_bot && strcmp(r->seats[i].player_id, bot_pid) == 0) {
            bot_slot = (int8_t)i;
            break;
        }
    }
    if (bot_slot < 0) return SH_LOBBY_ERR_BAD_TARGET;
    /* Remove spectator entry */
    ShSpectator *sps = room_spec_ptr(r);
    for (uint32_t i = 0u; i < r->spectator_count; i++) {
        if (sps[i].session_idx == applicant_session_idx) {
            if (i + 1u < r->spectator_count) {
                memmove(&sps[i], &sps[i + 1u], (r->spectator_count - i - 1u) * sizeof(ShSpectator));
            }
            r->spectator_count--;
            break;
        }
    }
    /* Rebind session player_id in pid_map from applicant_id -> bot_pid */
    pidmap_del(&lobby->pid_map, lobby->sessions, s->player_id);
    sh_strlcpy_safe(s->player_id, sizeof(s->player_id), bot_pid);
    (void)pidmap_put(&lobby->pid_map, lobby->sessions, s->player_id, applicant_session_idx);
    s->is_spectator = 0u;
    s->seat_idx = bot_slot;
    s->in_match = r->in_match;
    /* Convert bot seat into human seat */
    ShSeat *st = &r->seats[bot_slot];
    seat_free_settings(st);
    st->is_bot = 0u;
    st->session_idx = applicant_session_idx;
    sh_strlcpy_safe(st->name, sizeof(st->name), s->name);
    st->connected = s->connected;
    st->left = 0u;
    st->ready = 0u;
    st->owner = s->owner;
    st->card = s->card;
    st->loadout_json   = sh_strdup_opt(s->loadout_json);
    st->ops_json       = sh_strdup_opt(s->ops_json);
    st->not_owned_json = sh_strdup_opt(s->not_owned_json);
    st->diy_json       = sh_strdup_opt(s->diy_json);
    st->skins_json     = sh_strdup_opt(s->skins_json);
    if (r->bot_count > 0u) r->bot_count--;
    r->active_human_count++;
    r->dirty_gen++;
    presence_sync_session(lobby, applicant_session_idx);
    if (out_seat_idx) *out_seat_idx = bot_slot;
    return SH_LOBBY_OK;
}

SH_API void sh_lobby_set_result_replay(ShLobby *lobby, int32_t room_idx,
                                       const char *pub_json, const char *res_json,
                                       uint32_t seat_mask) {
    if (!lobby_valid_room(lobby, room_idx)) return;
    ShRoom *r = &lobby->rooms[room_idx];
    free(r->last_result_pub_json); r->last_result_pub_json = sh_strdup_opt(pub_json);
    free(r->last_result_json);     r->last_result_json = sh_strdup_opt(res_json);
    r->result_replay_mask = (r->last_result_pub_json && r->last_result_json) ? seat_mask : 0u;
}

SH_API void sh_lobby_clear_result_replay_seat(ShLobby *lobby, int32_t room_idx, int8_t seat_idx) {
    if (!lobby_valid_room(lobby, room_idx) || seat_idx < 0 || seat_idx >= SH_LOBBY_MAX_SEATS) return;
    ShRoom *r = &lobby->rooms[room_idx];
    r->result_replay_mask &= ~(UINT32_C(1) << (uint32_t)seat_idx);
    if (r->result_replay_mask == 0u) {
        free(r->last_result_pub_json); r->last_result_pub_json = NULL;
        free(r->last_result_json);     r->last_result_json = NULL;
    }
}

SH_API ShLobbyErr sh_lobby_kick_seat(ShLobby *lobby, int32_t host_session_idx, int8_t seat_idx,
                                     const char *opt_player_id, int64_t now_ms,
                                     int32_t *out_kicked_session_idx) {
    if (out_kicked_session_idx) *out_kicked_session_idx = -1;
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    ShRoom *r = &lobby->rooms[host->room_idx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (seat_idx < 0 || seat_idx >= r->capacity) return SH_LOBBY_ERR_BAD_TARGET;
    const ShSeat *st = &r->seats[seat_idx];
    if (!st->occupied || st->left || st->is_bot) return SH_LOBBY_ERR_BAD_TARGET;
    if (opt_player_id && opt_player_id[0] != '\0' && strcmp(st->player_id, opt_player_id) != 0) {
        return SH_LOBBY_ERR_BAD_TARGET;
    }
    if (st->session_idx == host_session_idx || st->session_idx < 0) return SH_LOBBY_ERR_BAD_TARGET;

    int32_t target_sidx = st->session_idx;
    if (out_kicked_session_idx) *out_kicked_session_idx = target_sidx;
    return sh_lobby_leave_room(lobby, target_sidx, now_ms, NULL);
}

SH_API ShLobbyErr sh_lobby_remove_spectator(ShLobby *lobby, int32_t host_session_idx,
                                            const char *player_id, int32_t *out_removed_session_idx) {
    if (out_removed_session_idx) *out_removed_session_idx = -1;
    if (!lobby_valid_session(lobby, host_session_idx) || !player_id || !player_id[0]) {
        return SH_LOBBY_ERR_BAD_MSG;
    }
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    ShRoom *r = &lobby->rooms[host->room_idx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;

    const ShSpectator *sp = room_spec_cptr(r);
    int32_t target_sidx = -1;
    for (uint32_t i = 0; i < r->spectator_count; i++) {
        if (strcmp(sp[i].player_id, player_id) == 0) {
            target_sidx = sp[i].session_idx;
            break;
        }
    }
    if (target_sidx < 0) return SH_LOBBY_ERR_BAD_TARGET;
    if (out_removed_session_idx) *out_removed_session_idx = target_sidx;
    return sh_lobby_leave_room(lobby, target_sidx, 0, NULL);
}

SH_API ShLobbyErr sh_lobby_like(ShLobby *lobby, int32_t session_idx, const char *target_player_id,
                                char *out_likes_json, size_t out_cap, int32_t *out_json_len) {
    if (out_json_len) *out_json_len = 0;
    if (!lobby_valid_session(lobby, session_idx) || !target_player_id || !target_player_id[0]) {
        return SH_LOBBY_ERR_BAD_MSG;
    }
    const ShSession *s = &lobby->sessions[session_idx];
    if (s->room_idx < 0 || !lobby_valid_room(lobby, s->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    ShRoom *r = &lobby->rooms[s->room_idx];
    if (r->in_match || !r->likes_active) return SH_LOBBY_ERR_WRONG_PHASE;

    int32_t from_i = -1;
    int32_t to_i = -1;
    for (uint8_t i = 0; i < r->likes_player_count; i++) {
        if (strcmp(r->likes_players[i], s->player_id) == 0) from_i = (int32_t)i;
        if (strcmp(r->likes_players[i], target_player_id) == 0) to_i = (int32_t)i;
    }
    if (from_i < 0) return s->is_spectator ? SH_LOBBY_ERR_SPECTATOR : SH_LOBBY_ERR_BAD_TARGET;
    if (strcmp(s->player_id, target_player_id) == 0 || to_i < 0) return SH_LOBBY_ERR_BAD_TARGET;

    uint32_t bit = UINT32_C(1) << (uint32_t)to_i;
    if ((r->likes_given_mask[from_i] & bit) != 0u) return SH_LOBBY_ERR_ALREADY;

    r->likes_given_mask[from_i] |= bit;
    r->likes_counts[to_i]++;

    if (out_likes_json && out_cap > 0u) {
        ShJsonBuf jb = { .data = out_likes_json, .len = 0, .cap = out_cap, .heap = false, .oom = false };
        jb_lit(&jb, "{\"t\":\"room.likes\",\"match\":");
        jb_u64(&jb, r->match_no ? r->match_no : 1u);
        jb_lit(&jb, ",\"from\":");
        jb_str(&jb, s->player_id);
        jb_lit(&jb, ",\"to\":");
        jb_str(&jb, target_player_id);
        jb_lit(&jb, ",\"counts\":{");
        bool first = true;
        for (uint8_t i = 0; i < r->likes_player_count; i++) {
            if (r->likes_counts[i] == 0u) continue;
            if (!first) jb_char(&jb, ',');
            first = false;
            jb_str(&jb, r->likes_players[i]);
            jb_char(&jb, ':');
            jb_u64(&jb, r->likes_counts[i]);
        }
        jb_lit(&jb, "}}");
        jb_finish(&jb);
        if (out_json_len) *out_json_len = (int32_t)jb.len;
    }
    return SH_LOBBY_OK;
}

SH_API int32_t sh_lobby_emit_likes_mine_json(const ShLobby *lobby, int32_t room_idx,
                                             const char *player_id, char *buf, size_t cap) {
    if (!lobby_valid_room(lobby, room_idx) || !player_id || !buf || cap < 32u) return 0;
    const ShRoom *r = &lobby->rooms[room_idx];
    if (r->in_match || !r->likes_active) return 0;
    int32_t me = -1;
    for (uint8_t i = 0; i < r->likes_player_count; i++) {
        if (strcmp(r->likes_players[i], player_id) == 0) { me = (int32_t)i; break; }
    }
    if (me < 0) return 0;
    ShJsonBuf jb = { .data = buf, .len = 0, .cap = cap, .heap = false, .oom = false };
    jb_lit(&jb, "{\"t\":\"room.likes\",\"match\":");
    jb_u64(&jb, r->match_no ? r->match_no : 1u);
    jb_lit(&jb, ",\"counts\":{");
    bool first = true;
    for (uint8_t i = 0; i < r->likes_player_count; i++) {
        if (r->likes_counts[i] == 0u) continue;
        if (!first) jb_char(&jb, ',');
        first = false;
        jb_str(&jb, r->likes_players[i]);
        jb_char(&jb, ':');
        jb_u64(&jb, r->likes_counts[i]);
    }
    jb_lit(&jb, "},\"mine\":[");
    bool first_m = true;
    for (uint8_t i = 0; i < r->likes_player_count; i++) {
        if ((r->likes_given_mask[me] & (UINT32_C(1) << i)) == 0u) continue;
        if (!first_m) jb_char(&jb, ',');
        first_m = false;
        jb_str(&jb, r->likes_players[i]);
    }
    jb_lit(&jb, "]}");
    jb_finish(&jb);
    return (int32_t)jb.len;
}

SH_API ShLobbyErr sh_lobby_set_loadout(ShLobby *lobby, int32_t session_idx,
                                       const char *loadout_json, const char *ops_json, const char *cs) {
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    ShSession *s = &lobby->sessions[session_idx];
    free(s->loadout_json); s->loadout_json = sh_strdup_opt(loadout_json);
    free(s->ops_json);     s->ops_json     = sh_strdup_opt(ops_json);
    sh_strlcpy_safe(s->loadout_cs, sizeof(s->loadout_cs), cs ? cs : "");
    if (s->room_idx >= 0 && !s->is_spectator && lobby_valid_room(lobby, s->room_idx)) {
        ShRoom *r = &lobby->rooms[s->room_idx];
        if (s->seat_idx >= 0 && s->seat_idx < r->capacity) {
            ShSeat *st = &r->seats[s->seat_idx];
            if (st->occupied && !st->is_bot && st->session_idx == session_idx) {
                free(st->loadout_json); st->loadout_json = sh_strdup_opt(loadout_json);
                free(st->ops_json);     st->ops_json     = sh_strdup_opt(ops_json);
                sh_strlcpy_safe(st->loadout_cs, sizeof(st->loadout_cs), cs ? cs : "");
            }
        }
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_ownership(ShLobby *lobby, int32_t session_idx,
                                         const char *not_owned_json, const char *cs) {
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    ShSession *s = &lobby->sessions[session_idx];
    free(s->not_owned_json); s->not_owned_json = sh_strdup_opt(not_owned_json);
    sh_strlcpy_safe(s->not_owned_cs, sizeof(s->not_owned_cs), cs ? cs : "");
    if (s->room_idx >= 0 && !s->is_spectator && lobby_valid_room(lobby, s->room_idx)) {
        ShRoom *r = &lobby->rooms[s->room_idx];
        if (s->seat_idx >= 0 && s->seat_idx < r->capacity) {
            ShSeat *st = &r->seats[s->seat_idx];
            if (st->occupied && !st->is_bot && st->session_idx == session_idx) {
                free(st->not_owned_json); st->not_owned_json = sh_strdup_opt(not_owned_json);
                sh_strlcpy_safe(st->not_owned_cs, sizeof(st->not_owned_cs), cs ? cs : "");
            }
        }
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_diy(ShLobby *lobby, int32_t session_idx,
                                   const char *diy_json, const char *cs) {
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    ShSession *s = &lobby->sessions[session_idx];
    free(s->diy_json); s->diy_json = sh_strdup_opt(diy_json);
    sh_strlcpy_safe(s->diy_cs, sizeof(s->diy_cs), cs ? cs : "");
    if (s->room_idx >= 0 && !s->is_spectator && lobby_valid_room(lobby, s->room_idx)) {
        ShRoom *r = &lobby->rooms[s->room_idx];
        if (s->seat_idx >= 0 && s->seat_idx < r->capacity) {
            ShSeat *st = &r->seats[s->seat_idx];
            if (st->occupied && !st->is_bot && st->session_idx == session_idx) {
                free(st->diy_json); st->diy_json = sh_strdup_opt(diy_json);
                sh_strlcpy_safe(st->diy_cs, sizeof(st->diy_cs), cs ? cs : "");
            }
        }
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_skins(ShLobby *lobby, int32_t session_idx, const char *skins_json) {
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    ShSession *s = &lobby->sessions[session_idx];
    free(s->skins_json); s->skins_json = sh_strdup_opt(skins_json);
    if (s->room_idx >= 0 && !s->is_spectator && lobby_valid_room(lobby, s->room_idx)) {
        ShRoom *r = &lobby->rooms[s->room_idx];
        if (s->seat_idx >= 0 && s->seat_idx < r->capacity) {
            ShSeat *st = &r->seats[s->seat_idx];
            if (st->occupied && !st->is_bot && st->session_idx == session_idx) {
                free(st->skins_json); st->skins_json = sh_strdup_opt(skins_json);
            }
        }
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_content_ready(ShLobby *lobby, int32_t session_idx, const char *cs, bool ok) {
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *s = &lobby->sessions[session_idx];
    if (s->room_idx < 0 || !lobby_valid_room(lobby, s->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    ShRoom *r = &lobby->rooms[s->room_idx];
    const char *ver_str = r->version_str[0] ? r->version_str : SH_LOBBY_DEFAULT_VERSION;
    const char *room_cs = lobby->versions ? sh_versions_cs_of(lobby->versions, ver_str) : SH_LOBBY_VANILLA_CS;
    if (cs && cs[0] && room_cs && strcmp(cs, room_cs) != 0) {
        return SH_LOBBY_OK; /* stale report for a previous version/content set */
    }
    uint8_t ns = ok ? 0u : 2u;
    if (s->is_spectator) {
        ShSpectator *sp = (r->spec_heap != NULL) ? r->spec_heap : r->spec_inline;
        for (uint32_t i = 0; i < r->spectator_count; i++) {
            if (sp[i].session_idx == session_idx) {
                if (sp[i].content_state != ns) {
                    sp[i].content_state = ns;
                    r->dirty_gen++;
                }
                break;
            }
        }
    } else if (s->seat_idx >= 0 && s->seat_idx < r->capacity) {
        ShSeat *st = &r->seats[s->seat_idx];
        if (st->occupied && st->session_idx == session_idx) {
            if (st->content_state != ns) {
                st->content_state = ns;
                r->dirty_gen++;
            }
        }
    }
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_set_supports_capacity(ShLobby *lobby, int32_t session_idx, bool supported) {
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    lobby->sessions[session_idx].supports_capacity = supported ? 1u : 0u;
    return SH_LOBBY_OK;
}

static bool sh_card_equal(const ShCard *a, const ShCard *b) {
    if (a->has_card != b->has_card) return false;
    if (!a->has_card) return true;
    return strcmp(a->char_id, b->char_id) == 0 &&
           strcmp(a->avatar, b->avatar) == 0 &&
           strcmp(a->bg, b->bg) == 0 &&
           strcmp(a->look, b->look) == 0 &&
           strcmp(a->avatar_look, b->avatar_look) == 0 &&
           a->bg_x == b->bg_x &&
           a->bg_y == b->bg_y &&
           a->bg_zoom == b->bg_zoom &&
           a->art_x == b->art_x &&
           a->art_y == b->art_y &&
           a->art_zoom == b->art_zoom &&
           a->trophies == b->trophies;
}

SH_API ShLobbyErr sh_lobby_set_card(ShLobby *lobby, int32_t session_idx, const ShCard *card,
                                    int64_t now_ms, bool *out_broadcast) {
    if (out_broadcast) *out_broadcast = false;
    if (!lobby_valid_session(lobby, session_idx) || !card) return SH_LOBBY_ERR_NOT_FOUND;
    ShSession *s = &lobby->sessions[session_idx];
    if (!sh_card_equal(&s->card, card)) {
        /* Token bucket: 6 changes per 10,000 ms (600 units, refill 600/10000 = 0.06/ms) */
        const uint32_t max_tok = 600u;
        if (s->card_bucket_ms == 0) {
            s->card_bucket_ms = now_ms;
            s->card_bucket_tokens_x100 = max_tok;
        } else if (now_ms > s->card_bucket_ms) {
            int64_t dt = now_ms - s->card_bucket_ms;
            uint64_t add = (uint64_t)dt * 6u / 100u; /* 600 / 10000 = 6 / 100 */
            if (add > 0u) {
                uint64_t nt = (uint64_t)s->card_bucket_tokens_x100 + add;
                s->card_bucket_tokens_x100 = (nt > max_tok) ? max_tok : (uint32_t)nt;
                s->card_bucket_ms = now_ms;
            }
        }
        if (s->card_bucket_tokens_x100 < 100u) {
            return SH_LOBBY_ERR_RATE;
        }
        s->card_bucket_tokens_x100 -= 100u;
        s->card = *card;
    }
    if (s->room_idx >= 0 && !s->is_spectator && lobby_valid_room(lobby, s->room_idx)) {
        ShRoom *r = &lobby->rooms[s->room_idx];
        if (s->seat_idx >= 0 && s->seat_idx < r->capacity) {
            ShSeat *st = &r->seats[s->seat_idx];
            if (st->occupied && !st->is_bot && st->session_idx == session_idx) {
                if (!sh_card_equal(&st->card, &s->card)) {
                    st->card = s->card;
                    r->dirty_gen++;
                    if (out_broadcast) *out_broadcast = true;
                }
            }
        }
    }
    return SH_LOBBY_OK;
}

static bool room_needs_content(const ShRoom *r) {
    if (!r) return false;
    if (r->modded) return true;
    const char *v = r->version_str[0] ? r->version_str : SH_LOBBY_DEFAULT_VERSION;
    return strcmp(v, SH_LOBBY_DEFAULT_VERSION) != 0;
}

static void room_reset_content_states(ShRoom *r) {
    uint8_t init_st = room_needs_content(r) ? 1u : 0u; /* 1 = loading, 0 = ready */
    for (uint8_t i = 0; i < r->capacity; i++) {
        if (r->seats[i].occupied && !r->seats[i].is_bot) {
            r->seats[i].content_state = init_st;
        }
    }
    ShSpectator *sp = (r->spec_heap != NULL) ? r->spec_heap : r->spec_inline;
    for (uint32_t i = 0; i < r->spectator_count; i++) {
        sp[i].content_state = init_st;
    }
}

SH_API void sh_lobby_set_versions(ShLobby *lobby, const struct ShVersionSets *versions,
                                  int64_t version_vote_ms, int64_t version_retry_ms) {
    if (!lobby) return;
    lobby->versions = versions;
    lobby->version_vote_ms = (version_vote_ms > 0) ? version_vote_ms : SH_VERSION_VOTE_MS_DEFAULT;
    lobby->version_retry_ms = (version_retry_ms > 0) ? version_retry_ms : 5000;
}

SH_API uint32_t sh_lobby_sweep_version_votes(ShLobby *lobby, int64_t now_ms,
                                             int32_t *out_expired_rooms, uint32_t max_out) {
    if (!lobby) return 0u;
    uint32_t cnt = 0u;
    int64_t retry_ms = (lobby->version_retry_ms > 0) ? lobby->version_retry_ms : 5000;
    for (uint32_t i = 0; i < lobby->room_cap; i++) {
        ShRoom *r = &lobby->rooms[i];
        if (!r->active || r->disposed || !r->version_vote_active) continue;
        if (now_ms >= r->version_vote_expires_ms) {
            r->version_vote_active = 0u;
            r->version_retry_at_ms = now_ms + retry_ms;
            r->dirty_gen++;
            if (out_expired_rooms && cnt < max_out) {
                out_expired_rooms[cnt] = (int32_t)i;
            }
            cnt++;
        }
    }
    return cnt;
}

static bool sh_version_supported(const ShLobby *lobby, const char *version) {
    if (!version || !version[0]) return false;
    if (lobby && lobby->versions) return sh_versions_is_enabled(lobby->versions, version);
    return strcmp(version, SH_LOBBY_DEFAULT_VERSION) == 0;
}

static void room_apply_version(const ShLobby *lobby, ShRoom *r, const char *version) {
    sh_strlcpy_safe(r->version_str, sizeof(r->version_str), version);
    if (lobby && lobby->versions) {
        r->difficulty = sh_versions_fallback_diff(lobby->versions, version, r->mode, r->difficulty);
        (void)sh_versions_resolve_mode_id(lobby->versions, version, r->mode, NULL, r->difficulty,
                                          r->mode_id, sizeof(r->mode_id), &r->difficulty);
        if (!sh_versions_solo_timed(lobby->versions, version)) {
            r->solo_unlimited = 0u;
        }
    } else {
        sh_strlcpy_safe(r->mode_id, sizeof(r->mode_id), sh_lobby_mode_id(r->mode, r->difficulty));
    }
    room_reset_content_states(r);
}

SH_API ShLobbyErr sh_lobby_propose_version(ShLobby *lobby, int32_t host_session_idx, const char *version,
                                           int64_t now_ms, bool *out_switched) {
    if (out_switched) *out_switched = false;
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    if (host->is_spectator) return SH_LOBBY_ERR_SPECTATOR;
    ShRoom *r = &lobby->rooms[host->room_idx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (r->in_match) return SH_LOBBY_ERR_ROOM_STARTED;
    if (r->queued) return SH_LOBBY_ERR_QUEUED;
    if (!sh_version_supported(lobby, version)) return SH_LOBBY_ERR_VERSION_UNKNOWN;
    const char *cur_ver = r->version_str[0] ? r->version_str : SH_LOBBY_DEFAULT_VERSION;
    if (strcmp(cur_ver, version) == 0) return SH_LOBBY_ERR_ALREADY;
    if (r->version_vote_active) return SH_LOBBY_ERR_VERSION_VOTE;
    free(r->last_result_pub_json); r->last_result_pub_json = NULL;
    free(r->last_result_json);     r->last_result_json = NULL;
    r->result_replay_mask = 0u;
    memset(r->ai_takeover_votes, 0, sizeof(r->ai_takeover_votes));
    if (r->version_propose_at_ms > 0 && now_ms < r->version_propose_at_ms + 300) return SH_LOBBY_ERR_RATE;
    if (r->version_retry_at_ms > 0 && now_ms < r->version_retry_at_ms) return SH_LOBBY_ERR_RATE;

    /* Check all active humans are connected */
    uint8_t vcnt = 0u;
    for (uint8_t i = 0; i < r->capacity; i++) {
        const ShSeat *st = &r->seats[i];
        if (!st->occupied || st->is_bot || st->left) continue;
        if (!st->connected) return SH_LOBBY_ERR_NOT_READY;
        vcnt++;
    }
    r->version_propose_at_ms = now_ms;
    if (vcnt <= 1u) {
        room_apply_version(lobby, r, version);
        r->dirty_gen++;
        if (out_switched) *out_switched = true;
        return SH_LOBBY_OK;
    }

    int64_t vote_ms = (lobby->version_vote_ms > 0) ? lobby->version_vote_ms : SH_VERSION_VOTE_MS_DEFAULT;
    r->version_vote_seq++;
    if (r->version_vote_seq == 0u) r->version_vote_seq = 1u;
    r->version_vote_active = 1u;
    r->version_vote_id = r->version_vote_seq;
    r->version_vote_expires_ms = now_ms + vote_ms;
    sh_strlcpy_safe(r->version_vote_proposer, sizeof(r->version_vote_proposer), host->player_id);
    sh_strlcpy_safe(r->version_vote_target, sizeof(r->version_vote_target), version);
    r->version_vote_voter_count = 0u;
    r->version_vote_agreed_mask = 0u;
    for (uint8_t i = 0; i < r->capacity && r->version_vote_voter_count < SH_LOBBY_MAX_SEATS; i++) {
        const ShSeat *st = &r->seats[i];
        if (!st->occupied || st->is_bot || st->left) continue;
        uint8_t vi = r->version_vote_voter_count++;
        sh_strlcpy_safe(r->version_vote_voters[vi], sizeof(r->version_vote_voters[0]), st->player_id);
        if (st->session_idx == host_session_idx) {
            r->version_vote_agreed_mask |= (UINT32_C(1) << vi);
        }
    }
    r->dirty_gen++;
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_version_vote(ShLobby *lobby, int32_t session_idx, uint32_t vote_id, bool agree,
                                        int64_t now_ms, bool *out_switched, bool *out_declined) {
    if (out_switched) *out_switched = false;
    if (out_declined) *out_declined = false;
    if (!lobby_valid_session(lobby, session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *s = &lobby->sessions[session_idx];
    if (s->room_idx < 0 || !lobby_valid_room(lobby, s->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    if (s->is_spectator) return SH_LOBBY_ERR_SPECTATOR;
    ShRoom *r = &lobby->rooms[s->room_idx];
    if (!r->version_vote_active) return SH_LOBBY_ERR_WRONG_PHASE;
    if (r->version_vote_id != vote_id) return SH_LOBBY_ERR_BAD_TARGET;

    int32_t vidx = -1;
    for (uint8_t i = 0; i < r->version_vote_voter_count; i++) {
        if (strcmp(r->version_vote_voters[i], s->player_id) == 0) {
            vidx = (int32_t)i;
            break;
        }
    }
    if (vidx < 0) return SH_LOBBY_ERR_BAD_TARGET;

    if (!agree) {
        int64_t retry_ms = (lobby->version_retry_ms > 0) ? lobby->version_retry_ms : 5000;
        r->version_vote_active = 0u;
        r->version_retry_at_ms = now_ms + retry_ms;
        r->dirty_gen++;
        if (out_declined) *out_declined = true;
        return SH_LOBBY_OK;
    }

    r->version_vote_agreed_mask |= (UINT32_C(1) << (uint32_t)vidx);
    uint32_t all_mask = (r->version_vote_voter_count >= 32u)
                            ? UINT32_MAX
                            : ((UINT32_C(1) << r->version_vote_voter_count) - 1u);
    if ((r->version_vote_agreed_mask & all_mask) == all_mask) {
        char target_ver[SH_VERSION_STR_MAX];
        sh_strlcpy_safe(target_ver, sizeof(target_ver), r->version_vote_target);
        r->version_vote_active = 0u;
        room_apply_version(lobby, r, target_ver);
        room_unready_non_host(r);
        if (out_switched) *out_switched = true;
    }
    r->dirty_gen++;
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_lobby_cancel_version_vote(ShLobby *lobby, int32_t host_session_idx, uint32_t vote_id) {
    if (!lobby_valid_session(lobby, host_session_idx)) return SH_LOBBY_ERR_NOT_FOUND;
    const ShSession *host = &lobby->sessions[host_session_idx];
    if (host->room_idx < 0 || !lobby_valid_room(lobby, host->room_idx)) return SH_LOBBY_ERR_NOT_IN_ROOM;
    if (host->is_spectator) return SH_LOBBY_ERR_SPECTATOR;
    ShRoom *r = &lobby->rooms[host->room_idx];
    if (r->host_session_idx != host_session_idx) return SH_LOBBY_ERR_NOT_HOST;
    if (!r->version_vote_active) return SH_LOBBY_ERR_WRONG_PHASE;
    if (r->version_vote_id != vote_id) return SH_LOBBY_ERR_BAD_TARGET;
    r->version_vote_active = 0u;
    r->dirty_gen++;
    return SH_LOBBY_OK;
}

/* ---- Indexed Public Listed Room Directory & Cached Wire JSON ---- */

static inline bool room_list_entry_less(const ShRoomListEntry *a, const ShRoomListEntry *b) {
    if (a->free_seats != b->free_seats) return a->free_seats < b->free_seats;
    if (a->created_at_ms != b->created_at_ms) return a->created_at_ms < b->created_at_ms;
    return a->room_idx < b->room_idx;
}

static void lobby_refresh_listed_cache(ShLobby *lobby) {
    if (lobby->list_sorted_gen == lobby->list_dirty_gen) return;

    uint32_t out_cnt = 0;
    ShRoomListEntry *top = lobby->list_cached_entries;

    /* Maintain sorted top-50 via insertion (O(L * log 50) worst, O(L) typical — zero malloc!) */
    for (uint32_t i = 0; i < lobby->listed_count; i++) {
        int32_t ridx = lobby->listed_rooms[i];
        const ShRoom *r = &lobby->rooms[ridx];
        if (!room_is_open_listed(lobby, r)) continue;

        uint8_t free_seats = (r->capacity > r->filled_count) ? (uint8_t)(r->capacity - r->filled_count) : 0u;
        if (out_cnt == SH_ROOM_LIST_MAX) {
            const ShRoomListEntry *worst = &top[SH_ROOM_LIST_MAX - 1];
            if (free_seats > worst->free_seats ||
                (free_seats == worst->free_seats && r->created_at_ms >= worst->created_at_ms)) {
                continue;
            }
        }

        ShRoomListEntry e;
        memset(&e, 0, sizeof(e));
        e.room_idx = ridx;
        e.code_key = r->code_key;
        e.version_hash = r->version_hash;
        e.exp_flags = r->exp_flags;
        e.created_at_ms = r->created_at_ms;
        e.enemy_hp_mul_x100 = r->enemy_hp_mul_x100;
        e.enemy_atk_mul_x100 = r->enemy_atk_mul_x100;
        e.enemy_hp_plan_len = r->enemy_hp_plan_len;
        if (r->enemy_hp_plan_len > 0u) memcpy(e.enemy_hp_plan, r->enemy_hp_plan, r->enemy_hp_plan_len * sizeof(ShEnemyHpSeg));
        e.humans = r->active_human_count;
        e.filled = r->filled_count;
        e.capacity = r->capacity;
        e.free_seats = free_seats;
        e.difficulty = r->difficulty;
        memcpy(e.code, r->code, 5u);
        if (r->host_session_idx >= 0 && lobby_valid_session(lobby, r->host_session_idx)) {
            sh_strlcpy_safe(e.host_name, sizeof(e.host_name), lobby->sessions[r->host_session_idx].name);
        }
        sh_strlcpy_safe(e.version_str, sizeof(e.version_str), r->version_str);

        uint32_t pos = (out_cnt < SH_ROOM_LIST_MAX) ? out_cnt++ : (SH_ROOM_LIST_MAX - 1u);
        while (pos > 0u && room_list_entry_less(&e, &top[pos - 1u])) {
            top[pos] = top[pos - 1u];
            pos--;
        }
        top[pos] = e;
    }

    lobby->list_cached_count = out_cnt;
    lobby->list_sorted_gen = lobby->list_dirty_gen;
}

SH_API uint32_t sh_lobby_list_rooms(ShLobby *lobby, ShRoomListEntry *out_entries, uint32_t max_out) {
    if (!lobby) return 0u;
    lobby_refresh_listed_cache(lobby);
    uint32_t n = lobby->list_cached_count;
    if (out_entries && max_out > 0u) {
        uint32_t copy = n < max_out ? n : max_out;
        memcpy(out_entries, lobby->list_cached_entries, (size_t)copy * sizeof(ShRoomListEntry));
        return copy;
    }
    return n;
}

SH_API int32_t sh_lobby_emit_room_list_json(ShLobby *lobby, char *buf, size_t cap) {
    if (!lobby) return -1;
    if (lobby->list_json_gen != lobby->list_dirty_gen) {
        lobby_refresh_listed_cache(lobby);
        ShJsonBuf jb = {
            .data = lobby->list_json_buf,
            .len = 0,
            .cap = lobby->list_json_cap,
            .heap = true,
            .oom = false
        };
        jb_lit(&jb, "{\"rooms\":[");
        for (uint32_t i = 0; i < lobby->list_cached_count; i++) {
            const ShRoomListEntry *e = &lobby->list_cached_entries[i];
            if (i > 0u) jb_char(&jb, ',');
            jb_lit(&jb, "{\"code\":");
            jb_str(&jb, e->code);
            jb_lit(&jb, ",\"host\":");
            jb_str(&jb, e->host_name);
            jb_lit(&jb, ",\"humans\":");
            jb_u64(&jb, e->humans);
            jb_lit(&jb, ",\"filled\":");
            jb_u64(&jb, e->filled);
            jb_lit(&jb, ",\"capacity\":");
            jb_u64(&jb, e->capacity);
            jb_lit(&jb, ",\"difficulty\":");
            jb_str(&jb, sh_diff_str(e->difficulty));
            if (e->version_hash != 0u && e->version_str[0] != '\0') {
                jb_lit(&jb, ",\"version\":");
                jb_str(&jb, e->version_str);
            }
            jb_lit(&jb, ",\"experimental\":");
            jb_experimental(&jb, e->exp_flags, SH_ROOM_COOP, e->capacity,
                            e->enemy_hp_mul_x100, e->enemy_atk_mul_x100,
                            e->enemy_hp_plan, e->enemy_hp_plan_len);
            jb_char(&jb, '}');
        }
        jb_lit(&jb, "]}");
        if (jb.oom) {
            lobby->list_json_buf = jb.data;
            lobby->list_json_cap = jb.cap;
            return -1;
        }
        jb_finish(&jb);
        lobby->list_json_buf = jb.data;
        lobby->list_json_len = jb.len;
        lobby->list_json_cap = jb.cap;
        lobby->list_json_gen = lobby->list_dirty_gen;
    }

    if (buf && cap > lobby->list_json_len) {
        memcpy(buf, lobby->list_json_buf, lobby->list_json_len + 1u);
    } else if (buf && cap > 0u) {
        memcpy(buf, lobby->list_json_buf, cap - 1u);
        buf[cap - 1u] = '\0';
    }
    return (int32_t)lobby->list_json_len;
}

SH_API int32_t sh_lobby_emit_presence_json(const ShLobby *lobby, uint64_t seq, int64_t now_ms,
                                           char *buf, size_t cap) {
    if (!lobby) return -1;
    ShJsonBuf jb = { .data = buf, .len = 0, .cap = cap, .heap = false, .oom = false };
    jb_lit(&jb, "{\"t\":\"presence.state\",\"online\":");
    jb_u64(&jb, lobby->online_count);
    jb_lit(&jb, ",\"seq\":");
    jb_u64(&jb, seq);
    jb_lit(&jb, ",\"serverNow\":");
    jb_i64(&jb, now_ms);
    if (lobby->caps.maintenance) {
        jb_lit(&jb, ",\"maintenance\":true");
    }
    jb_char(&jb, '}');
    jb_finish(&jb);
    return (int32_t)jb.len;
}

SH_API int32_t sh_lobby_emit_room_state_json(const ShLobby *lobby, int32_t room_idx, int64_t now_ms,
                                             char *buf, size_t cap) {
    if (!lobby_valid_room(lobby, room_idx)) return -1;
    const ShRoom *r = &lobby->rooms[room_idx];
    ShJsonBuf jb = { .data = buf, .len = 0, .cap = cap, .heap = false, .oom = false };

    const char *ver_str = (r->version_str[0] != '\0') ? r->version_str : SH_LOBBY_DEFAULT_VERSION;
    const char *mid_str = (r->mode_id[0] != '\0') ? r->mode_id : sh_lobby_mode_id(r->mode, r->difficulty);
    bool is_non_def_ver = (strcmp(ver_str, SH_LOBBY_DEFAULT_VERSION) != 0);
    bool is_laddered = lobby->versions ? sh_versions_laddered(lobby->versions, ver_str, r->mode) : false;
    bool needs_content = room_needs_content(r);
    const char *room_cs = lobby->versions ? sh_versions_cs_of(lobby->versions, ver_str) : SH_LOBBY_VANILLA_CS;

    jb_lit(&jb, "{\"t\":\"room.state\"");
    if (r->ai_takeover) {
        jb_lit(&jb, ",\"aiTakeoverEnabled\":true,\"aiTakeoverVotes\":[");
        bool first_v = true;
        for (uint32_t vi = 0u; vi < SH_AI_TAKEOVER_MAX_VOTES; vi++) {
            const ShAiTakeoverVote *v = &r->ai_takeover_votes[vi];
            if (!v->active) continue;
            if (!first_v) jb_char(&jb, ',');
            first_v = false;
            char vid_s[16];
            snprintf(vid_s, sizeof(vid_s), "%u", v->vote_id);
            jb_lit(&jb, "{\"id\":");
            jb_str(&jb, vid_s);
            jb_lit(&jb, ",\"applicantId\":");
            jb_str(&jb, v->applicant_id);
            jb_lit(&jb, ",\"applicantName\":");
            jb_str(&jb, v->applicant_name);
            jb_lit(&jb, ",\"botId\":");
            jb_str(&jb, v->bot_id);
            jb_lit(&jb, ",\"expiresAt\":");
            jb_i64(&jb, v->expires_ms);
            jb_lit(&jb, ",\"eligible\":[");
            for (uint8_t ei = 0u; ei < v->eligible_count; ei++) {
                if (ei > 0u) jb_char(&jb, ',');
                jb_str(&jb, v->eligible_ids[ei]);
            }
            jb_lit(&jb, "],\"yes\":[");
            bool fy = true;
            for (uint8_t ei = 0u; ei < v->eligible_count; ei++) {
                if (v->yes_mask & (UINT32_C(1) << ei)) {
                    if (!fy) jb_char(&jb, ',');
                    fy = false;
                    jb_str(&jb, v->eligible_ids[ei]);
                }
            }
            jb_lit(&jb, "],\"no\":[");
            bool fn = true;
            for (uint8_t ei = 0u; ei < v->eligible_count; ei++) {
                if (v->no_mask & (UINT32_C(1) << ei)) {
                    if (!fn) jb_char(&jb, ',');
                    fn = false;
                    jb_str(&jb, v->eligible_ids[ei]);
                }
            }
            jb_lit(&jb, "]}");
        }
        jb_char(&jb, ']');
    }
    jb_lit(&jb, ",\"code\":");
    jb_str(&jb, r->code);
    jb_lit(&jb, ",\"hostId\":");
    if (r->host_session_idx >= 0 && lobby_valid_session(lobby, r->host_session_idx)) {
        jb_str(&jb, lobby->sessions[r->host_session_idx].player_id);
    } else {
        jb_lit(&jb, "null");
    }
    jb_lit(&jb, ",\"mode\":");
    jb_lit(&jb, (r->mode == SH_ROOM_SOLO) ? "\"solo\"" : "\"coop\"");
    jb_lit(&jb, ",\"difficulty\":");
    jb_str(&jb, sh_diff_str(r->difficulty));
    if (is_laddered) {
        jb_lit(&jb, ",\"modeId\":");
        jb_str(&jb, mid_str);
    }
    if (is_non_def_ver) {
        jb_lit(&jb, ",\"version\":");
        jb_str(&jb, ver_str);
    }
    jb_lit(&jb, ",\"aiPicksLast\":");
    jb_lit(&jb, r->ai_picks_last ? "true" : "false");
    jb_lit(&jb, ",\"inMatch\":");
    jb_lit(&jb, r->in_match ? "true" : "false");
    jb_lit(&jb, ",\"source\":");
    jb_lit(&jb, (r->source == SH_SRC_MATCHMAKING) ? "\"matchmaking\"" : "\"private\"");
    jb_lit(&jb, ",\"experimental\":");
    jb_experimental(&jb, r->exp_flags, r->mode, r->capacity, r->enemy_hp_mul_x100, r->enemy_atk_mul_x100,
                    r->enemy_hp_plan, r->enemy_hp_plan_len);
    jb_lit(&jb, ",\"revival\":{\"enabled\":");
    jb_lit(&jb, (r->mode == SH_ROOM_COOP && (r->exp_flags & SH_EXP_REVIVAL)) ? "true" : "false");
    jb_lit(&jb, "},\"content\":{\"cs\":");
    jb_str(&jb, room_cs);
    jb_lit(&jb, ",\"vanilla\":true");
    if (is_non_def_ver) {
        jb_lit(&jb, ",\"version\":");
        jb_str(&jb, ver_str);
    }
    jb_lit(&jb, ",\"plugins\":[]},\"seats\":[");

    uint8_t dto_slots = (r->mode == SH_ROOM_SOLO) ? SH_LOBBY_SOLO_DTO_SEATS : r->capacity;
    for (uint8_t i = 0; i < dto_slots; i++) {
        if (i > 0u) jb_char(&jb, ',');
        const ShSeat *st = (i < r->capacity) ? &r->seats[i] : NULL;
        if (!st || !st->occupied) {
            jb_lit(&jb, "null");
            continue;
        }
        jb_lit(&jb, "{\"seat\":");
        jb_u64(&jb, i);
        jb_lit(&jb, ",\"playerId\":");
        jb_str(&jb, st->player_id);
        jb_lit(&jb, ",\"name\":");
        jb_str(&jb, st->name);
        jb_lit(&jb, ",\"isBot\":");
        jb_lit(&jb, st->is_bot ? "true" : "false");
        jb_lit(&jb, ",\"ready\":");
        jb_lit(&jb, st->ready ? "true" : "false");
        jb_lit(&jb, ",\"connected\":");
        jb_lit(&jb, (st->connected && !st->left) ? "true" : "false");
        jb_lit(&jb, ",\"revivalVote\":");
        if (st->is_bot || st->revival_vote == 0u) {
            jb_lit(&jb, "null");
        } else {
            jb_lit(&jb, (st->revival_vote == 2u) ? "true" : "false");
        }
        if (st->is_bot) {
            jb_lit(&jb, ",\"band\":");
            if (st->band_id[0]) jb_str(&jb, st->band_id);
            else jb_lit(&jb, "null");
        } else {
            if (st->card.has_card) {
                const ShCard *cd = &st->card;
                bool first_cf = true;
                jb_lit(&jb, ",\"card\":{");
                if (cd->char_id[0]) {
                    jb_lit(&jb, "\"charId\":"); jb_str(&jb, cd->char_id);
                    first_cf = false;
                }
                if (cd->avatar[0]) {
                    if (!first_cf) jb_char(&jb, ',');
                    jb_lit(&jb, "\"avatar\":"); jb_str(&jb, cd->avatar);
                    first_cf = false;
                }
                if (cd->char_id[0] && cd->look[0]) {
                    if (!first_cf) jb_char(&jb, ',');
                    jb_lit(&jb, "\"look\":"); jb_str(&jb, cd->look);
                    first_cf = false;
                }
                if (cd->avatar[0] && cd->avatar_look[0]) {
                    if (!first_cf) jb_char(&jb, ',');
                    jb_lit(&jb, "\"avatarLook\":"); jb_str(&jb, cd->avatar_look);
                    first_cf = false;
                }
                if (cd->bg[0]) {
                    if (!first_cf) jb_char(&jb, ',');
                    jb_lit(&jb, "\"bg\":"); jb_str(&jb, cd->bg);
                    first_cf = false;
                    if (cd->bg_y >= 0) { jb_lit(&jb, ",\"bgY\":"); jb_i64(&jb, cd->bg_y); }
                    if (cd->bg_x >= 0) { jb_lit(&jb, ",\"bgX\":"); jb_i64(&jb, cd->bg_x); }
                    if (cd->bg_zoom >= 100) { jb_lit(&jb, ",\"bgZoom\":"); jb_i64(&jb, cd->bg_zoom); }
                }
                if (cd->char_id[0] && cd->art_x >= 0 && cd->art_y >= 0 && cd->art_zoom >= 100) {
                    if (!first_cf) jb_char(&jb, ',');
                    jb_lit(&jb, "\"artX\":"); jb_i64(&jb, cd->art_x);
                    jb_lit(&jb, ",\"artY\":"); jb_i64(&jb, cd->art_y);
                    jb_lit(&jb, ",\"artZoom\":"); jb_i64(&jb, cd->art_zoom);
                    first_cf = false;
                }
                if (cd->trophies > 0u) {
                    if (!first_cf) jb_char(&jb, ',');
                    jb_lit(&jb, "\"trophies\":"); jb_u64(&jb, cd->trophies);
                }
                jb_char(&jb, '}');
            }
            if (st->owner) {
                jb_lit(&jb, ",\"owner\":true");
            }
            if (needs_content) {
                const char *cst = (st->content_state == 0u) ? "ready"
                                : (st->content_state == 2u) ? "failed" : "loading";
                jb_lit(&jb, ",\"content\":");
                jb_str(&jb, cst);
            }
        }
        jb_char(&jb, '}');
    }

    jb_lit(&jb, "],\"spectators\":[");
    const ShSpectator *sp = room_spec_cptr(r);
    for (uint32_t i = 0; i < r->spectator_count; i++) {
        if (i > 0u) jb_char(&jb, ',');
        jb_lit(&jb, "{\"playerId\":");
        jb_str(&jb, sp[i].player_id);
        jb_lit(&jb, ",\"name\":");
        jb_str(&jb, sp[i].name);
        jb_lit(&jb, ",\"connected\":");
        jb_lit(&jb, sp[i].connected ? "true" : "false");
        if (sp[i].owner) jb_lit(&jb, ",\"owner\":true");
        if (needs_content) {
            const char *cst = (sp[i].content_state == 0u) ? "ready"
                            : (sp[i].content_state == 2u) ? "failed" : "loading";
            jb_lit(&jb, ",\"content\":");
            jb_str(&jb, cst);
        }
        jb_char(&jb, '}');
    }
    jb_char(&jb, ']');
    {
        uint32_t max_spec = sh_lobby_max_spectators(lobby);
        if (max_spec > 0u && max_spec != SH_LOBBY_DEFAULT_MAX_SPECTATORS) {
            jb_lit(&jb, ",\"maxSpectators\":");
            jb_u64(&jb, max_spec);
        }
    }

    if (r->version_vote_active) {
        int64_t rem = (r->version_vote_expires_ms > now_ms) ? (r->version_vote_expires_ms - now_ms) : 0;
        jb_lit(&jb, ",\"versionVote\":{\"id\":");
        jb_u64(&jb, r->version_vote_id);
        jb_lit(&jb, ",\"proposerId\":");
        jb_str(&jb, r->version_vote_proposer);
        jb_lit(&jb, ",\"version\":");
        jb_str(&jb, r->version_vote_target);
        jb_lit(&jb, ",\"voters\":[");
        for (uint8_t i = 0; i < r->version_vote_voter_count; i++) {
            if (i > 0u) jb_char(&jb, ',');
            jb_str(&jb, r->version_vote_voters[i]);
        }
        jb_lit(&jb, "],\"agreed\":[");
        bool first_ag = true;
        for (uint8_t i = 0; i < r->version_vote_voter_count; i++) {
            if ((r->version_vote_agreed_mask & (UINT32_C(1) << i)) == 0u) continue;
            if (!first_ag) jb_char(&jb, ',');
            first_ag = false;
            jb_str(&jb, r->version_vote_voters[i]);
        }
        jb_lit(&jb, "],\"remainingMs\":");
        jb_i64(&jb, rem);
        jb_char(&jb, '}');
    }

    if (r->test) jb_lit(&jb, ",\"test\":true");
    if (r->solo_unlimited) jb_lit(&jb, ",\"soloUnlimited\":true");
    if (r->listed) jb_lit(&jb, ",\"listed\":true");
    jb_char(&jb, '}');
    jb_finish(&jb);
    return (int32_t)jb.len;
}

/* ---- Presence Slicing & O(expired log N) Grace Sweeper ---- */

SH_API uint32_t sh_lobby_collect_presence_slice(ShLobby *lobby, int64_t now_ms, uint32_t flags,
                                                uint32_t *cursor_inout, int32_t *out_session_idxs, uint32_t max_out) {
    if (!lobby || !cursor_inout || !out_session_idxs || max_out == 0u) return 0u;
    uint32_t cursor = *cursor_inout;
    uint32_t out_n = 0u;
    uint32_t lobby_n = lobby->presence_lobby_cnt;
    uint32_t match_n = lobby->presence_match_cnt;
    bool scan_lobby = (flags == 0u) || ((flags & (SH_PRESENCE_LOBBY_ONLY | SH_PRESENCE_FORCE_ALL)) != 0u);
    bool scan_match = (flags & (SH_PRESENCE_MATCH_DUE | SH_PRESENCE_FORCE_ALL)) != 0u;
    bool force_match = (flags & SH_PRESENCE_FORCE_ALL) != 0u;

    if (scan_lobby && cursor < lobby_n) {
        while (cursor < lobby_n && out_n < max_out) {
            int32_t sidx = lobby->presence_lobby[cursor++];
            ShSession *s = &lobby->sessions[sidx];
            s->presence_sent_ms = now_ms;
            s->presence_seq = lobby->presence_seq;
            out_session_idxs[out_n++] = sidx;
        }
    }
    if (scan_match && out_n < max_out) {
        uint32_t m_start = scan_lobby ? ((cursor > lobby_n) ? (cursor - lobby_n) : 0u) : cursor;
        while (m_start < match_n && out_n < max_out) {
            int32_t sidx = lobby->presence_match[m_start++];
            ShSession *s = &lobby->sessions[sidx];
            if (force_match || (now_ms - s->presence_sent_ms) >= SH_PRESENCE_IN_MATCH_MS) {
                s->presence_sent_ms = now_ms;
                s->presence_seq = lobby->presence_seq;
                out_session_idxs[out_n++] = sidx;
            }
        }
        cursor = scan_lobby ? (lobby_n + m_start) : m_start;
    }

    *cursor_inout = cursor;
    return out_n;
}

SH_API uint32_t sh_lobby_sweep_expired(ShLobby *lobby, int64_t now_ms,
                                       ShLobbyExpireEvent *out_events, uint32_t max_events) {
    if (!lobby) return 0u;
    uint32_t emitted = 0u;
    while (lobby->grace_count > 0u && lobby->grace_heap[0].deadline_ms <= now_ms) {
        if (out_events && emitted >= max_events) break;
        int32_t sidx = lobby->grace_heap[0].session_idx;
        grace_clear(lobby, sidx);
        if (!lobby_valid_session(lobby, sidx)) continue;
        ShSession *s = &lobby->sessions[sidx];
        if (s->connected || s->room_idx < 0 || !lobby_valid_room(lobby, s->room_idx)) continue;
        int32_t ridx = s->room_idx;
        if (lobby->rooms[ridx].in_match) continue;

        uint32_t sid = s->session_id;
        uint32_t rkey = lobby->rooms[ridx].code_key;
        bool disposed = false;
        sh_lobby_leave_room(lobby, sidx, now_ms, &disposed);
        int32_t new_host = (!disposed && lobby_valid_room(lobby, ridx))
                         ? lobby->rooms[ridx].host_session_idx : -1;
        if (out_events) {
            out_events[emitted] = (ShLobbyExpireEvent){
                .session_idx = sidx,
                .session_id = sid,
                .room_idx = ridx,
                .room_code_key = rkey,
                .new_host_session_idx = new_host,
                .room_disposed = disposed ? 1u : 0u
            };
        }
        emitted++;
    }
    return emitted;
}

/* =========================================================================
 * Part B: Exact Coop Matchmaking Engine (ShMatchmaker)
 * ========================================================================= */

typedef struct PopKey {
    uint32_t matchmaking_ver;
    uint32_t version_hash;
    uint8_t  difficulty;
    uint8_t  required;
} PopKey;

static inline uint64_t popkey_hash(PopKey k) {
    uint64_t h = ((uint64_t)k.matchmaking_ver << 32) ^ (uint64_t)k.version_hash;
    h ^= ((uint64_t)k.difficulty << 16) ^ ((uint64_t)k.required << 24);
    return sh_mix64(h);
}

static inline bool popkey_eq(PopKey a, PopKey b) {
    return a.matchmaking_ver == b.matchmaking_ver &&
           a.version_hash == b.version_hash &&
           a.difficulty == b.difficulty &&
           a.required == b.required;
}

typedef struct PopSlot {
    PopKey   key;
    uint64_t hash;
    uint32_t count;
    uint8_t  used;
} PopSlot;

typedef struct PopMap {
    PopSlot *slots;
    uint32_t cap;
    uint32_t count;
} PopMap;

static bool popmap_init(PopMap *m, uint32_t cap_hint) {
    uint32_t cap = sh_next_pow2(cap_hint);
    m->slots = (PopSlot *)calloc(cap, sizeof(PopSlot));
    if (!m->slots) return false;
    m->cap = cap;
    m->count = 0;
    return true;
}

static void popmap_free(PopMap *m) {
    free(m->slots);
    m->slots = NULL;
    m->cap = 0;
    m->count = 0;
}

static bool popmap_grow(PopMap *m) {
    uint32_t ncap = m->cap ? (m->cap << 1) : 64u;
    PopSlot *ns = (PopSlot *)calloc(ncap, sizeof(PopSlot));
    if (!ns) return false;
    uint32_t mask = ncap - 1u;
    for (uint32_t i = 0; i < m->cap; i++) {
        if (!m->slots[i].used) continue;
        uint32_t pos = (uint32_t)(m->slots[i].hash & mask);
        while (ns[pos].used) pos = (pos + 1u) & mask;
        ns[pos] = m->slots[i];
    }
    free(m->slots);
    m->slots = ns;
    m->cap = ncap;
    return true;
}

static uint32_t popmap_get(const PopMap *m, PopKey key) {
    if (!m->slots || m->count == 0) return 0u;
    uint64_t h = popkey_hash(key);
    uint32_t mask = m->cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (m->slots[pos].used) {
        if (popkey_eq(m->slots[pos].key, key)) return m->slots[pos].count;
        pos = (pos + 1u) & mask;
    }
    return 0u;
}

static void popmap_add(PopMap *m, PopKey key, int32_t delta) {
    if (delta == 0) return;
    if ((m->count + 1u) * 10u >= m->cap * 7u) {
        if (!popmap_grow(m)) return;
    }
    uint64_t h = popkey_hash(key);
    uint32_t mask = m->cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (m->slots[pos].used) {
        if (popkey_eq(m->slots[pos].key, key)) {
            int64_t nv = (int64_t)m->slots[pos].count + delta;
            if (nv <= 0) {
                uint32_t hole = pos;
                uint32_t scan = (hole + 1u) & mask;
                while (m->slots[scan].used) {
                    uint32_t ideal = (uint32_t)(m->slots[scan].hash & mask);
                    if (((hole - ideal) & mask) < ((scan - ideal) & mask)) {
                        m->slots[hole] = m->slots[scan];
                        hole = scan;
                    }
                    scan = (scan + 1u) & mask;
                }
                m->slots[hole].used = 0u;
                m->count--;
            } else {
                m->slots[pos].count = (uint32_t)nv;
            }
            return;
        }
        pos = (pos + 1u) & mask;
    }
    if (delta > 0) {
        m->slots[pos] = (PopSlot){ .key = key, .hash = h, .count = (uint32_t)delta, .used = 1u };
        m->count++;
    }
}

/* Scratch types for zero-alloc-per-pump pool solving */
typedef struct MmPoolItem {
    PopKey   key;
    uint64_t sequence;
    int32_t  party_idx;
} MmPoolItem;

typedef struct MmBucketMeta {
    uint32_t start;
    uint32_t count;
    uint32_t cursor;
} MmBucketMeta;

struct ShMatchmaker {
    ShMmConfig cfg;
    bool       paused;
    uint64_t   sequence;
    uint32_t   next_party_id;
    uint32_t   next_ticket_id;
    uint32_t   next_offer_id;

    /* Party slab */
    ShMmParty *parties;
    int32_t   *party_free;
    uint32_t   party_cap;
    uint32_t   party_free_cnt;
    uint32_t   party_count;
    uint32_t   entry_count;

    /* Active party dense list (for fast iteration in pumpPools/sweep) */
    int32_t   *active_parties;
    int32_t   *party_active_slot;
    uint32_t   active_party_cnt;

    /* Offer slab */
    ShMmOffer *offers;
    int32_t   *offer_free;
    uint32_t   offer_cap;
    uint32_t   offer_free_cnt;
    uint32_t   offer_count;
    int32_t   *active_offers;
    int32_t   *offer_active_slot;
    uint32_t   active_offer_cnt;

    /* O(1) Lookups */
    U32Map     session_to_party; /* session_id -> party_idx */
    U32Map     offer_id_map;     /* offer_id -> offer_idx */
    AddrCapMap addr_counts;      /* addr_hash -> queued count (stored in .rooms) */
    PopMap     waiting_pop;      /* PopKey -> waiting players */

    /* Reusable pumpPools scratch buffers */
    MmPoolItem   *pool_items;
    uint32_t      pool_items_cap;
    int32_t      *pool_parties;
    uint32_t      pool_parties_cap;
    uint8_t      *pool_used;
    uint32_t     *pool_seen_epoch;
    uint32_t      pool_flags_cap;
    uint64_t     *opt_keys;
    uint32_t     *opt_key_live;
    uint32_t      opt_keys_cap;
    int32_t      *party_own_slot;
    uint32_t      party_own_cap;
    MmBucketMeta *buckets;
    uint32_t      buckets_cap;
    int32_t      *bucket_entries;
    uint32_t      bucket_entries_cap;
};

static bool mm_grow_parties(ShMatchmaker *mm, uint32_t ncap) {
    ShMmParty *np = (ShMmParty *)realloc(mm->parties, (size_t)ncap * sizeof(ShMmParty));
    if (!np) return false;
    mm->parties = np;
    int32_t *nf = (int32_t *)realloc(mm->party_free, (size_t)ncap * sizeof(int32_t));
    if (!nf) return false;
    mm->party_free = nf;
    int32_t *na = (int32_t *)realloc(mm->active_parties, (size_t)ncap * sizeof(int32_t));
    if (!na) return false;
    mm->active_parties = na;
    int32_t *ns = (int32_t *)realloc(mm->party_active_slot, (size_t)ncap * sizeof(int32_t));
    if (!ns) return false;
    mm->party_active_slot = ns;
    for (uint32_t i = mm->party_cap; i < ncap; i++) {
        memset(&mm->parties[i], 0, sizeof(ShMmParty));
        mm->parties[i].offer_idx = -1;
        mm->party_active_slot[i] = -1;
    }
    for (uint32_t i = ncap; i > mm->party_cap; i--) {
        mm->party_free[mm->party_free_cnt++] = (int32_t)(i - 1u);
    }
    mm->party_cap = ncap;
    return true;
}

static bool mm_grow_offers(ShMatchmaker *mm, uint32_t ncap) {
    ShMmOffer *no = (ShMmOffer *)realloc(mm->offers, (size_t)ncap * sizeof(ShMmOffer));
    if (!no) return false;
    mm->offers = no;
    int32_t *nf = (int32_t *)realloc(mm->offer_free, (size_t)ncap * sizeof(int32_t));
    if (!nf) return false;
    mm->offer_free = nf;
    int32_t *na = (int32_t *)realloc(mm->active_offers, (size_t)ncap * sizeof(int32_t));
    if (!na) return false;
    mm->active_offers = na;
    int32_t *ns = (int32_t *)realloc(mm->offer_active_slot, (size_t)ncap * sizeof(int32_t));
    if (!ns) return false;
    mm->offer_active_slot = ns;
    for (uint32_t i = mm->offer_cap; i < ncap; i++) {
        memset(&mm->offers[i], 0, sizeof(ShMmOffer));
        mm->offer_active_slot[i] = -1;
    }
    for (uint32_t i = ncap; i > mm->offer_cap; i--) {
        mm->offer_free[mm->offer_free_cnt++] = (int32_t)(i - 1u);
    }
    mm->offer_cap = ncap;
    return true;
}

SH_API ShMatchmaker *sh_mm_create(const ShMmConfig *cfg) {
    ShMatchmaker *mm = (ShMatchmaker *)calloc(1, sizeof(ShMatchmaker));
    if (!mm) return NULL;
    mm->cfg.max_entries = cfg ? cfg->max_entries : 0u;
    mm->cfg.max_per_addr = cfg ? cfg->max_per_addr : 0u;
    mm->cfg.wait_ms = (cfg && cfg->wait_ms > 0) ? cfg->wait_ms : SH_MM_WAIT_MS_DEFAULT;
    mm->cfg.accept_ms = (cfg && cfg->accept_ms > 0) ? cfg->accept_ms : SH_MM_ACCEPT_MS_DEFAULT;
    mm->next_party_id = 1u;
    mm->next_ticket_id = 1u;
    mm->next_offer_id = 1u;

    if (!u32map_init(&mm->session_to_party, 512u) ||
        !u32map_init(&mm->offer_id_map, 128u) ||
        !addrmap_init(&mm->addr_counts, 256u) ||
        !popmap_init(&mm->waiting_pop, 128u) ||
        !mm_grow_parties(mm, 256u) ||
        !mm_grow_offers(mm, 64u)) {
        sh_mm_destroy(mm);
        return NULL;
    }
    return mm;
}

SH_API void sh_mm_destroy(ShMatchmaker *mm) {
    if (!mm) return;
    free(mm->parties);
    free(mm->party_free);
    free(mm->active_parties);
    free(mm->party_active_slot);
    free(mm->offers);
    free(mm->offer_free);
    free(mm->active_offers);
    free(mm->offer_active_slot);
    free(mm->pool_items);
    free(mm->pool_parties);
    free(mm->pool_used);
    free(mm->pool_seen_epoch);
    free(mm->opt_keys);
    free(mm->opt_key_live);
    free(mm->party_own_slot);
    free(mm->buckets);
    free(mm->bucket_entries);
    u32map_free(&mm->session_to_party);
    u32map_free(&mm->offer_id_map);
    addrmap_free(&mm->addr_counts);
    popmap_free(&mm->waiting_pop);
    free(mm);
}

static void mm_pop_adjust_party(ShMatchmaker *mm, const ShMmParty *p, int32_t sign) {
    int32_t delta = sign * (int32_t)p->size;
    for (uint8_t di = 0; di < p->diff_count; di++) {
        for (uint8_t ci = 0; ci < p->cap_count; ci++) {
            PopKey pk = {
                .matchmaking_ver = p->matchmaking_ver,
                .version_hash = p->version_hash,
                .difficulty = p->diffs[di],
                .required = p->caps[ci]
            };
            popmap_add(&mm->waiting_pop, pk, delta);
        }
    }
}

static void mm_free_party_slot(ShMatchmaker *mm, int32_t pidx, bool was_waiting) {
    ShMmParty *p = &mm->parties[pidx];
    if (!p->active) return;
    if (was_waiting) mm_pop_adjust_party(mm, p, -1);

    for (uint8_t i = 0; i < p->size; i++) {
        u32map_del(&mm->session_to_party, p->member_session_ids[i]);
        if (p->member_addr_hashes[i] != 0u) {
            addrmap_add(&mm->addr_counts, p->member_addr_hashes[i], -1, 0, 0);
        }
    }
    if (mm->entry_count >= p->size) mm->entry_count -= p->size;
    if (mm->party_count > 0u) mm->party_count--;

    int32_t aslot = mm->party_active_slot[pidx];
    if (aslot >= 0) {
        uint32_t last = mm->active_party_cnt - 1u;
        if ((uint32_t)aslot != last) {
            int32_t moved = mm->active_parties[last];
            mm->active_parties[aslot] = moved;
            mm->party_active_slot[moved] = aslot;
        }
        mm->active_party_cnt--;
        mm->party_active_slot[pidx] = -1;
    }
    p->active = 0u;
    p->offer_idx = -1;
    mm->party_free[mm->party_free_cnt++] = pidx;
}

static void mm_free_offer_slot(ShMatchmaker *mm, int32_t oidx) {
    ShMmOffer *o = &mm->offers[oidx];
    if (!o->active) return;
    u32map_del(&mm->offer_id_map, o->offer_id);
    int32_t aslot = mm->offer_active_slot[oidx];
    if (aslot >= 0) {
        uint32_t last = mm->active_offer_cnt - 1u;
        if ((uint32_t)aslot != last) {
            int32_t moved = mm->active_offers[last];
            mm->active_offers[aslot] = moved;
            mm->offer_active_slot[moved] = aslot;
        }
        mm->active_offer_cnt--;
        mm->offer_active_slot[oidx] = -1;
    }
    o->active = 0u;
    if (mm->offer_count > 0u) mm->offer_count--;
    mm->offer_free[mm->offer_free_cnt++] = oidx;
}

static inline uint64_t mm_party_own_key(const ShMmParty *p, uint8_t required) {
    if (p->is_room_party) {
        return sh_exp_option_key_ex(p->exp_flags, p->caps[0], p->enemy_hp_mul_x100, p->enemy_atk_mul_x100,
                                    p->enemy_hp_plan, p->enemy_hp_plan_len);
    }
    if (p->has_custom_config) {
        return sh_exp_option_key_ex(p->exp_flags, required, p->enemy_hp_mul_x100, p->enemy_atk_mul_x100,
                                    p->enemy_hp_plan, p->enemy_hp_plan_len);
    }
    return 0u;
}

static inline ShMmReason mm_peer_reason(ShMmReason r) {
    switch (r) {
        case SH_MM_REASON_CANCELLED:    return SH_MM_REASON_PEER_CANCELLED;
        case SH_MM_REASON_DISCONNECTED: return SH_MM_REASON_PEER_DISCONNECTED;
        case SH_MM_REASON_EXPIRED:      return SH_MM_REASON_PEER_DISCONNECTED;
        case SH_MM_REASON_UNAVAILABLE:  return SH_MM_REASON_PEER_LEFT;
        default:                        return r;
    }
}

SH_API void sh_mm_set_paused(ShMatchmaker *mm, bool paused) {
    if (!mm) return;
    mm->paused = paused;
    if (paused) sh_mm_clear(mm, SH_MM_REASON_MAINTENANCE);
}

SH_API void sh_mm_clear(ShMatchmaker *mm, ShMmReason reason) {
    if (!mm) return;
    while (mm->active_offer_cnt > 0u) {
        mm_free_offer_slot(mm, mm->active_offers[mm->active_offer_cnt - 1u]);
    }
    while (mm->active_party_cnt > 0u) {
        int32_t pidx = mm->active_parties[mm->active_party_cnt - 1u];
        bool was_wait = (mm->parties[pidx].offer_idx < 0);
        mm->parties[pidx].last_reason = (uint8_t)reason;
        mm_free_party_slot(mm, pidx, was_wait);
    }
}

SH_API int32_t sh_mm_join(ShMatchmaker *mm, const ShMmJoinReq *req, int64_t now_ms, ShLobbyErr *out_err) {
    if (out_err) *out_err = SH_LOBBY_OK;
    if (!mm || !req) {
        if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
        return -1;
    }
    if (mm->paused) {
        if (out_err) *out_err = SH_LOBBY_ERR_MAINTENANCE;
        return -1;
    }
    if (req->member_count == 0u || req->member_count > SH_LOBBY_MAX_SEATS ||
        req->diff_count == 0u || req->diff_count > SH_DIFF_COUNT ||
        req->cap_count == 0u || req->cap_count > SH_MM_MAX_CAPS ||
        !sh_exp_valid_multiplier(req->enemy_hp_mul_x100) ||
        !sh_exp_valid_multiplier(req->enemy_atk_mul_x100)) {
        if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
        return -1;
    }

    /* Deduplicate & validate difficulties (preserve asked order) */
    uint8_t diffs[SH_DIFF_COUNT];
    uint8_t dcnt = 0;
    for (uint8_t i = 0; i < req->diff_count; i++) {
        uint8_t d = req->diffs[i];
        if (d >= SH_DIFF_COUNT) {
            if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
            return -1;
        }
        bool dup = false;
        for (uint8_t j = 0; j < dcnt; j++) if (diffs[j] == d) dup = true;
        if (!dup) diffs[dcnt++] = d;
    }

    /* Deduplicate & sort capacities ascending */
    uint8_t caps[SH_MM_MAX_CAPS];
    uint8_t ccnt = 0;
    for (uint8_t i = 0; i < req->cap_count; i++) {
        uint8_t c = req->caps[i];
        if (!sh_exp_valid_capacity(SH_ROOM_COOP, c)) {
            if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
            return -1;
        }
        bool dup = false;
        for (uint8_t j = 0; j < ccnt; j++) if (caps[j] == c) dup = true;
        if (!dup) caps[ccnt++] = c;
    }
    for (uint8_t i = 1; i < ccnt; i++) {
        uint8_t v = caps[i];
        uint8_t j = i;
        while (j > 0u && caps[j - 1u] > v) {
            caps[j] = caps[j - 1u];
            j--;
        }
        caps[j] = v;
    }

    bool is_room = (req->is_room_party != 0u) || (req->room_code_key != 0u);
    if (is_room) {
        if (dcnt != 1u || ccnt != 1u || req->member_count > caps[0] ||
            (req->exp_flags & SH_EXP_PRIVATE_ONLY_MASK)) {
            if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
            return -1;
        }
    } else if (req->member_count != 1u) {
        if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
        return -1;
    }

    uint8_t asked = req->rules_mask ? (req->rules_mask & (SH_RULE_STANDARD | SH_RULE_EXPERIMENTAL | SH_RULE_CUSTOM))
                                    : SH_RULE_WILDCARD_MASK;
    uint8_t wildcards = asked & SH_RULE_WILDCARD_MASK;
    bool has_custom = (!is_room) && ((asked & SH_RULE_CUSTOM) != 0u);
    uint32_t exp_flags = req->exp_flags & SH_EXP_ALL_VALID_MASK;
    uint16_t hp = norm_mul(req->enemy_hp_mul_x100);
    ShEnemyHpSeg cplan[SH_MAX_HP_PLAN_SEGS];
    memset(cplan, 0, sizeof(cplan));
    if (!sh_exp_valid_hp_plan(req->enemy_hp_plan, req->enemy_hp_plan_len)) {
        if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
        return -1;
    }
    uint8_t clen = (req->enemy_hp_plan_len > 0u)
                       ? sh_exp_canonical_hp_plan(req->enemy_hp_plan, req->enemy_hp_plan_len, cplan, &hp)
                       : 0u;
    uint16_t atk = norm_mul(req->enemy_atk_mul_x100);

    if (has_custom) {
        if (exp_flags & SH_EXP_PRIVATE_ONLY_MASK) {
            if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
            return -1;
        }
        /* Custom options must change at least one rule in EVERY requested capacity */
        for (uint8_t i = 0; i < ccnt; i++) {
            uint32_t cf = sh_exp_canonicalize(exp_flags, SH_ROOM_COOP, caps[i]);
            if (!sh_exp_rule_changed(cf, hp, atk) && clen < 2u) {
                if (out_err) *out_err = SH_LOBBY_ERR_BAD_MSG;
                return -1;
            }
        }
    }

    /* Validate member uniqueness & not already queued */
    for (uint8_t i = 0; i < req->member_count; i++) {
        uint32_t sid = req->member_session_ids[i];
        if (sid == 0u) {
            if (out_err) *out_err = SH_LOBBY_ERR_BAD_TARGET;
            return -1;
        }
        for (uint8_t j = 0; j < i; j++) {
            if (req->member_session_ids[j] == sid) {
                if (out_err) *out_err = SH_LOBBY_ERR_BAD_TARGET;
                return -1;
            }
        }
        if (u32map_get(&mm->session_to_party, sid) >= 0) {
            if (out_err) *out_err = SH_LOBBY_ERR_QUEUED;
            return -1;
        }
    }

    /* Queue admission caps */
    if (mm->cfg.max_entries > 0u && mm->entry_count + req->member_count > mm->cfg.max_entries) {
        if (out_err) *out_err = SH_LOBBY_ERR_RATE;
        return -1;
    }
    if (mm->cfg.max_per_addr > 0u) {
        uint64_t uniq[SH_LOBBY_MAX_SEATS];
        uint32_t add_cnt[SH_LOBBY_MAX_SEATS];
        uint8_t nu = 0;
        for (uint8_t i = 0; i < req->member_count; i++) {
            uint64_t a = req->member_addr_hashes[i];
            if (!a) continue;
            uint8_t pos = nu;
            for (uint8_t j = 0; j < nu; j++) {
                if (uniq[j] == a) { pos = j; break; }
            }
            if (pos == nu) {
                uniq[nu] = a;
                add_cnt[nu] = 1u;
                nu++;
            } else {
                add_cnt[pos]++;
            }
        }
        for (uint8_t i = 0; i < nu; i++) {
            const AddrCapSlot *sl = addrmap_find(&mm->addr_counts, uniq[i]);
            uint32_t cur = sl ? sl->rooms : 0u;
            if (cur + add_cnt[i] > mm->cfg.max_per_addr) {
                if (out_err) *out_err = SH_LOBBY_ERR_RATE;
                return -1;
            }
        }
    }

    if (mm->party_free_cnt == 0u) {
        uint32_t ncap = mm->party_cap ? (mm->party_cap << 1) : 256u;
        if (!mm_grow_parties(mm, ncap)) {
            if (out_err) *out_err = SH_LOBBY_ERR_OOM;
            return -1;
        }
    }

    int32_t pidx = mm->party_free[--mm->party_free_cnt];
    ShMmParty *p = &mm->parties[pidx];
    memset(p, 0, sizeof(ShMmParty));
    p->party_id = mm->next_party_id++;
    p->sequence = ++mm->sequence;
    p->matchmaking_ver = req->matchmaking_ver;
    p->version_hash = req->version_hash;
    p->room_code_key = req->room_code_key;
    p->offer_idx = -1;
    p->joined_at_ms = now_ms;
    p->expires_at_ms = now_ms + mm->cfg.wait_ms;
    p->exp_flags = is_room ? sh_exp_canonicalize(exp_flags, SH_ROOM_COOP, caps[0]) : exp_flags;
    p->enemy_hp_mul_x100 = hp;
    p->enemy_atk_mul_x100 = atk;
    p->enemy_hp_plan_len = clen;
    if (clen > 0u) memcpy(p->enemy_hp_plan, cplan, clen * sizeof(ShEnemyHpSeg));
    p->size = req->member_count;
    p->is_room_party = is_room ? 1u : 0u;
    p->has_custom_config = has_custom ? 1u : 0u;
    p->rules_mask = is_room ? 0u : wildcards;
    p->asked_mask = is_room ? 0u : asked;
    p->diff_count = dcnt;
    memcpy(p->diffs, diffs, dcnt);
    p->cap_count = ccnt;
    memcpy(p->caps, caps, ccnt);
    p->active_diff = diffs[0];
    p->active_required = caps[0];
    p->last_reason = SH_MM_REASON_NONE;
    p->active = 1u;

    for (uint8_t i = 0; i < p->size; i++) {
        p->member_session_ids[i] = req->member_session_ids[i];
        p->member_addr_hashes[i] = req->member_addr_hashes[i];
        p->member_ticket_ids[i] = mm->next_ticket_id++;
        p->member_accepted[i] = 0u;
        u32map_put(&mm->session_to_party, p->member_session_ids[i], pidx);
        if (p->member_addr_hashes[i] != 0u) {
            addrmap_add(&mm->addr_counts, p->member_addr_hashes[i], +1, 0, 0);
        }
    }

    mm->party_active_slot[pidx] = (int32_t)mm->active_party_cnt;
    mm->active_parties[mm->active_party_cnt++] = pidx;
    mm->party_count++;
    mm->entry_count += p->size;
    mm_pop_adjust_party(mm, p, +1);
    return pidx;
}

/* ---- Exact pumpPools() with Bitset 0/1 Subset-Sum Suffix DP ---- */

static int cmp_pool_item(const void *pa, const void *pb) {
    const MmPoolItem *a = (const MmPoolItem *)pa;
    const MmPoolItem *b = (const MmPoolItem *)pb;
    /* required DESC first! */
    if (a->key.required != b->key.required) {
        return (a->key.required > b->key.required) ? -1 : 1;
    }
    if (a->key.matchmaking_ver != b->key.matchmaking_ver) {
        return (a->key.matchmaking_ver < b->key.matchmaking_ver) ? -1 : 1;
    }
    if (a->key.version_hash != b->key.version_hash) {
        return (a->key.version_hash < b->key.version_hash) ? -1 : 1;
    }
    if (a->key.difficulty != b->key.difficulty) {
        return (a->key.difficulty < b->key.difficulty) ? -1 : 1;
    }
    /* Strict FIFO sequence ASC within pool */
    if (a->sequence != b->sequence) {
        return (a->sequence < b->sequence) ? -1 : 1;
    }
    return 0;
}

static bool mm_ensure_scratch(ShMatchmaker *mm, uint32_t items_need, uint32_t pool_need,
                              uint32_t opt_need, uint32_t bucket_need, uint32_t bentries_need) {
    if (items_need > mm->pool_items_cap) {
        uint32_t nc = mm->pool_items_cap ? mm->pool_items_cap : 256u;
        while (nc < items_need) nc <<= 1;
        MmPoolItem *p = (MmPoolItem *)realloc(mm->pool_items, (size_t)nc * sizeof(MmPoolItem));
        if (!p) return false;
        mm->pool_items = p;
        mm->pool_items_cap = nc;
    }
    if (pool_need > mm->pool_parties_cap) {
        uint32_t nc = mm->pool_parties_cap ? mm->pool_parties_cap : 256u;
        while (nc < pool_need) nc <<= 1;
        int32_t *p = (int32_t *)realloc(mm->pool_parties, (size_t)nc * sizeof(int32_t));
        if (!p) return false;
        mm->pool_parties = p;
        mm->pool_parties_cap = nc;
    }
    if (pool_need > mm->pool_flags_cap) {
        uint32_t nc = mm->pool_flags_cap ? mm->pool_flags_cap : 256u;
        while (nc < pool_need) nc <<= 1;
        uint8_t *u = (uint8_t *)realloc(mm->pool_used, (size_t)nc * sizeof(uint8_t));
        if (!u) return false;
        mm->pool_used = u;
        uint32_t *e = (uint32_t *)realloc(mm->pool_seen_epoch, (size_t)nc * sizeof(uint32_t));
        if (!e) return false;
        mm->pool_seen_epoch = e;
        mm->pool_flags_cap = nc;
    }
    if (pool_need > mm->party_own_cap) {
        uint32_t nc = mm->party_own_cap ? mm->party_own_cap : 256u;
        while (nc < pool_need) nc <<= 1;
        int32_t *o = (int32_t *)realloc(mm->party_own_slot, (size_t)nc * sizeof(int32_t));
        if (!o) return false;
        mm->party_own_slot = o;
        mm->party_own_cap = nc;
    }
    if (opt_need > mm->opt_keys_cap) {
        uint32_t nc = mm->opt_keys_cap ? mm->opt_keys_cap : 64u;
        while (nc < opt_need) nc <<= 1;
        uint64_t *k = (uint64_t *)realloc(mm->opt_keys, (size_t)nc * sizeof(uint64_t));
        if (!k) return false;
        mm->opt_keys = k;
        uint32_t *l = (uint32_t *)realloc(mm->opt_key_live, (size_t)nc * sizeof(uint32_t));
        if (!l) return false;
        mm->opt_key_live = l;
        mm->opt_keys_cap = nc;
    }
    if (bucket_need > mm->buckets_cap) {
        uint32_t nc = mm->buckets_cap ? mm->buckets_cap : 512u;
        while (nc < bucket_need) nc <<= 1;
        MmBucketMeta *b = (MmBucketMeta *)realloc(mm->buckets, (size_t)nc * sizeof(MmBucketMeta));
        if (!b) return false;
        mm->buckets = b;
        mm->buckets_cap = nc;
    }
    if (bentries_need > mm->bucket_entries_cap) {
        uint32_t nc = mm->bucket_entries_cap ? mm->bucket_entries_cap : 512u;
        while (nc < bentries_need) nc <<= 1;
        int32_t *be = (int32_t *)realloc(mm->bucket_entries, (size_t)nc * sizeof(int32_t));
        if (!be) return false;
        mm->bucket_entries = be;
        mm->bucket_entries_cap = nc;
    }
    return true;
}

/* Wildcard kind indices: 0 = BOTH (STD|EXP), 1 = STD only, 2 = EXP only */
static inline int32_t wildcard_kind_of(uint8_t rules_mask) {
    if (rules_mask == SH_RULE_WILDCARD_MASK) return 0;
    if (rules_mask == SH_RULE_STANDARD) return 1;
    if (rules_mask == SH_RULE_EXPERIMENTAL) return 2;
    return -1;
}

/* Insertion sort for small candidate list (<= 256 elements) by sequence ASC */
typedef struct MmCand {
    uint64_t sequence;
    int32_t  pool_pos;
    uint8_t  size;
    uint8_t  is_bringer;
} MmCand;

static void sort_cands(MmCand *arr, uint32_t n) {
    for (uint32_t i = 1u; i < n; i++) {
        MmCand v = arr[i];
        uint32_t j = i;
        while (j > 0u && arr[j - 1u].sequence > v.sequence) {
            arr[j] = arr[j - 1u];
            j--;
        }
        arr[j] = v;
    }
}

static int32_t mm_create_offer(ShMatchmaker *mm, const PopKey *pk, uint64_t opt_key,
                               const int32_t *party_idxs, uint8_t party_cnt, int64_t now_ms) {
    if (mm->offer_free_cnt == 0u) {
        uint32_t ncap = mm->offer_cap ? (mm->offer_cap << 1) : 64u;
        if (!mm_grow_offers(mm, ncap)) return -1;
    }
    int32_t oidx = mm->offer_free[--mm->offer_free_cnt];
    ShMmOffer *o = &mm->offers[oidx];
    memset(o, 0, sizeof(ShMmOffer));
    o->offer_id = mm->next_offer_id++;
    o->matchmaking_ver = pk->matchmaking_ver;
    o->version_hash = pk->version_hash;
    o->option_key = opt_key;
    o->difficulty = pk->difficulty;
    o->required = pk->required;
    o->party_count = party_cnt;
    o->active = 1u;

    /* Extract canonical experimental options from option_key */
    o->exp_flags = (uint32_t)(opt_key & 0x3FFu);
    o->enemy_hp_mul_x100 = (uint16_t)((opt_key >> 15) & 0x3FFu);
    o->enemy_atk_mul_x100 = (uint16_t)((opt_key >> 25) & 0x3FFu);
    o->enemy_hp_plan_len = 0u;
    for (uint8_t i = 0; i < party_cnt; i++) {
        const ShMmParty *sp = &mm->parties[party_idxs[i]];
        if (sp->enemy_hp_plan_len >= 2u && mm_party_own_key(sp, pk->required) == opt_key) {
            o->enemy_hp_plan_len = sp->enemy_hp_plan_len;
            memcpy(o->enemy_hp_plan, sp->enemy_hp_plan, sp->enemy_hp_plan_len * sizeof(ShEnemyHpSeg));
            break;
        }
    }

    int64_t deadline = now_ms + mm->cfg.accept_ms;
    for (uint8_t i = 0; i < party_cnt; i++) {
        int32_t pidx = party_idxs[i];
        ShMmParty *p = &mm->parties[pidx];
        o->party_idxs[i] = pidx;
        if (p->expires_at_ms < deadline) deadline = p->expires_at_ms;

        /* Transition party from waiting -> offered */
        mm_pop_adjust_party(mm, p, -1);
        p->offer_idx = oidx;
        p->active_diff = pk->difficulty;
        p->active_required = pk->required;
        p->last_reason = SH_MM_REASON_NONE;
        memset(p->member_accepted, 0, p->size);
    }
    o->deadline_ms = deadline;

    u32map_put(&mm->offer_id_map, o->offer_id, oidx);
    mm->offer_active_slot[oidx] = (int32_t)mm->active_offer_cnt;
    mm->active_offers[mm->active_offer_cnt++] = oidx;
    mm->offer_count++;
    return oidx;
}

SH_API uint32_t sh_mm_pump_pools(ShMatchmaker *mm, int64_t now_ms, int32_t *out_offer_idxs, uint32_t max_out) {
    if (!mm || mm->paused || mm->active_party_cnt == 0u) return 0u;

    /* 1. Count total (party, diff, cap) pool items for waiting parties */
    uint32_t total_items = 0;
    for (uint32_t i = 0; i < mm->active_party_cnt; i++) {
        const ShMmParty *p = &mm->parties[mm->active_parties[i]];
        if (p->offer_idx >= 0) continue;
        total_items += (uint32_t)p->diff_count * (uint32_t)p->cap_count;
    }
    if (total_items == 0u) return 0u;
    if (!mm_ensure_scratch(mm, total_items, 0u, 0u, 0u, 0u)) return 0u;

    uint32_t item_n = 0;
    for (uint32_t i = 0; i < mm->active_party_cnt; i++) {
        int32_t pidx = mm->active_parties[i];
        const ShMmParty *p = &mm->parties[pidx];
        if (p->offer_idx >= 0) continue;
        for (uint8_t di = 0; di < p->diff_count; di++) {
            for (uint8_t ci = 0; ci < p->cap_count; ci++) {
                mm->pool_items[item_n++] = (MmPoolItem){
                    .key = {
                        .matchmaking_ver = p->matchmaking_ver,
                        .version_hash = p->version_hash,
                        .difficulty = p->diffs[di],
                        .required = p->caps[ci]
                    },
                    .sequence = p->sequence,
                    .party_idx = pidx
                };
            }
        }
    }

    /* 2. Sort pools by required DESC, then pool key, then FIFO sequence ASC */
    qsort(mm->pool_items, item_n, sizeof(MmPoolItem), cmp_pool_item);

    uint32_t created = 0u;
    uint32_t seen_epoch = 1u;

    /* 3. Process each contiguous pool group */
    uint32_t group_start = 0;
    while (group_start < item_n) {
        PopKey pk = mm->pool_items[group_start].key;
        uint32_t group_end = group_start + 1u;
        while (group_end < item_n && popkey_eq(mm->pool_items[group_end].key, pk)) {
            group_end++;
        }

        uint8_t required = pk.required;
        uint32_t max_pool = group_end - group_start;
        if (!mm_ensure_scratch(mm, 0u, max_pool, 64u, 0u, 0u)) break;

        /* Filter out parties already claimed by an earlier larger-capacity pool */
        uint32_t pool_n = 0;
        for (uint32_t i = group_start; i < group_end; i++) {
            int32_t pidx = mm->pool_items[i].party_idx;
            if (mm->parties[pidx].offer_idx < 0) {
                mm->pool_parties[pool_n++] = pidx;
            }
        }
        group_start = group_end;
        if (pool_n == 0u) continue;

        /* Collect option keys: 4 legacy options first (exact parity with LEGACY_OPTIONS) */
        uint32_t opt_n = 0;
        uint64_t legacy[4] = {
            sh_exp_option_key(0u, required, 100u, 100u),
            sh_exp_option_key(SH_EXP_DISABLE_SHARED, required, 100u, 100u),
            sh_exp_option_key(SH_EXP_REVIVAL, required, 100u, 100u),
            sh_exp_option_key(SH_EXP_REVIVAL | SH_EXP_DISABLE_SHARED, required, 100u, 100u)
        };
        for (uint32_t k = 0; k < 4u; k++) {
            mm->opt_keys[opt_n] = legacy[k];
            mm->opt_key_live[opt_n] = 0u;
            opt_n++;
        }

        memset(mm->pool_used, 0, pool_n);
        memset(mm->pool_seen_epoch, 0, pool_n * sizeof(uint32_t));

        uint32_t total_bucket_entries = 0;
        for (uint32_t i = 0; i < pool_n; i++) {
            const ShMmParty *p = &mm->parties[mm->pool_parties[i]];
            uint64_t own = mm_party_own_key(p, required);
            if (own != 0u) {
                int32_t found_k = -1;
                for (uint32_t k = 0; k < opt_n; k++) {
                    if (mm->opt_keys[k] == own) {
                        found_k = (int32_t)k;
                        break;
                    }
                }
                if (found_k < 0) {
                    if (!mm_ensure_scratch(mm, 0u, 0u, opt_n + 1u, 0u, 0u)) goto done_pump;
                    found_k = (int32_t)opt_n;
                    mm->opt_keys[opt_n] = own;
                    mm->opt_key_live[opt_n] = 0u;
                    opt_n++;
                }
                mm->party_own_slot[i] = found_k;
                mm->opt_key_live[found_k]++;
                total_bucket_entries++;
            } else {
                mm->party_own_slot[i] = -1;
            }
            if (!p->is_room_party && wildcard_kind_of(p->rules_mask) >= 0) {
                total_bucket_entries++;
            }
        }

        /* Build flat CSR size x kind buckets: kind 0..2 = wildcards, kind 3..(3+opt_n-1) = option_keys */
        uint32_t kinds = 3u + opt_n;
        uint32_t total_buckets = (uint32_t)required * kinds;
        if (!mm_ensure_scratch(mm, 0u, 0u, 0u, total_buckets, total_bucket_entries)) goto done_pump;

        memset(mm->buckets, 0, total_buckets * sizeof(MmBucketMeta));
        for (uint32_t i = 0; i < pool_n; i++) {
            const ShMmParty *p = &mm->parties[mm->pool_parties[i]];
            if (p->size == 0u || p->size > required) continue;
            uint32_t base = (uint32_t)(p->size - 1u) * kinds;
            if (mm->party_own_slot[i] >= 0) {
                mm->buckets[base + 3u + (uint32_t)mm->party_own_slot[i]].count++;
            }
            if (!p->is_room_party) {
                int32_t wk = wildcard_kind_of(p->rules_mask);
                if (wk >= 0) mm->buckets[base + (uint32_t)wk].count++;
            }
        }

        uint32_t off = 0;
        for (uint32_t b = 0; b < total_buckets; b++) {
            mm->buckets[b].start = off;
            mm->buckets[b].cursor = 0u;
            off += mm->buckets[b].count;
            mm->buckets[b].count = 0u; /* reuse as write index */
        }

        for (uint32_t i = 0; i < pool_n; i++) {
            const ShMmParty *p = &mm->parties[mm->pool_parties[i]];
            if (p->size == 0u || p->size > required) continue;
            uint32_t base = (uint32_t)(p->size - 1u) * kinds;
            if (mm->party_own_slot[i] >= 0) {
                MmBucketMeta *bm = &mm->buckets[base + 3u + (uint32_t)mm->party_own_slot[i]];
                mm->bucket_entries[bm->start + bm->count++] = (int32_t)i;
            }
            if (!p->is_room_party) {
                int32_t wk = wildcard_kind_of(p->rules_mask);
                if (wk >= 0) {
                    MmBucketMeta *bm = &mm->buckets[base + (uint32_t)wk];
                    mm->bucket_entries[bm->start + bm->count++] = (int32_t)i;
                }
            }
        }

        /* 4. Leader loop (FIFO sequence ASC) */
        for (uint32_t li = 0; li < pool_n; li++) {
            if (mm->pool_used[li]) continue;
            int32_t lpidx = mm->pool_parties[li];
            const ShMmParty *leader = &mm->parties[lpidx];
            if (leader->size > required) continue;
            uint32_t remaining = (uint32_t)(required - leader->size);
            int32_t leader_own = mm->party_own_slot[li];

            /* Fast path: full-room party matches immediately */
            if (remaining == 0u) {
                uint64_t opt_key = (leader_own >= 0) ? mm->opt_keys[leader_own] : mm->opt_keys[0];
                mm->pool_used[li] = 1u;
                if (leader_own >= 0 && mm->opt_key_live[leader_own] > 0u) mm->opt_key_live[leader_own]--;
                int32_t oidx = mm_create_offer(mm, &pk, opt_key, &lpidx, 1u, now_ms);
                if (oidx >= 0) {
                    if (out_offer_idxs && created < max_out) out_offer_idxs[created] = oidx;
                    created++;
                }
                continue;
            }

            uint32_t k_begin = leader->is_room_party ? (uint32_t)leader_own : 0u;
            uint32_t k_end = leader->is_room_party ? ((uint32_t)leader_own + 1u) : opt_n;

            bool     has_best = false;
            uint64_t best_opt_key = 0u;
            uint32_t best_cnt = 0u;
            int32_t  best_pos[SH_LOBBY_MAX_SEATS];
            uint64_t best_seq[SH_LOBBY_MAX_SEATS];

            uint32_t mask_lim = (1u << (remaining + 1u)) - 1u;

            for (uint32_t ki = k_begin; ki < k_end; ki++) {
                uint64_t option_key = mm->opt_keys[ki];
                bool ruled = sh_exp_key_is_ruled(option_key);
                uint8_t rule_bit = ruled ? SH_RULE_EXPERIMENTAL : SH_RULE_STANDARD;
                bool brings = ((int32_t)ki == leader_own);
                if (!brings && !(leader->rules_mask & rule_bit)) continue;

                /* Critical needsParty invariant: changed rules require at least one bringer */
                bool needs_party = ruled && !brings;
                if (needs_party && mm->opt_key_live[ki] == 0u) continue;

                /* Gather candidates from 3 compatible buckets per size 1..remaining */
                uint32_t want_kinds[3] = {
                    0u,                                   /* WC_BOTH */
                    ruled ? 2u : 1u,                      /* WC_EXP or WC_STD */
                    3u + ki                               /* exact option_key */
                };

                MmCand cands[256];
                uint32_t cand_n = 0;
                uint32_t epoch = ++seen_epoch;
                if (epoch == 0u) {
                    memset(mm->pool_seen_epoch, 0, pool_n * sizeof(uint32_t));
                    epoch = ++seen_epoch;
                }

                for (uint32_t sz = 1u; sz <= remaining; sz++) {
                    uint32_t max_take = remaining / sz;
                    uint32_t base = (sz - 1u) * kinds;
                    for (uint32_t w = 0; w < 3u; w++) {
                        MmBucketMeta *bm = &mm->buckets[base + want_kinds[w]];
                        if (bm->count == 0u) continue;
                        const int32_t *entries = mm->bucket_entries + bm->start;
                        while (bm->cursor < bm->count) {
                            int32_t ppos = entries[bm->cursor];
                            if ((uint32_t)ppos <= li || mm->pool_used[ppos]) {
                                bm->cursor++;
                            } else {
                                break;
                            }
                        }
                        uint32_t taken = 0u;
                        for (uint32_t ci = bm->cursor; ci < bm->count && taken < max_take; ci++) {
                            int32_t ppos = entries[ci];
                            if (mm->pool_used[ppos] || mm->pool_seen_epoch[ppos] == epoch) continue;
                            mm->pool_seen_epoch[ppos] = epoch;
                            if (cand_n < 256u) {
                                const ShMmParty *cp = &mm->parties[mm->pool_parties[ppos]];
                                cands[cand_n++] = (MmCand){
                                    .sequence = cp->sequence,
                                    .pool_pos = ppos,
                                    .size = cp->size,
                                    .is_bringer = (mm->party_own_slot[ppos] == (int32_t)ki) ? 1u : 0u
                                };
                            }
                            taken++;
                        }
                    }
                }

                if (cand_n == 0u) continue;
                sort_cands(cands, cand_n);

                /* Bitset 0/1 Subset-Sum Suffix DP (2 bit-ops per candidate!) */
                uint32_t reach[257];
                uint32_t with_p[257];
                reach[cand_n] = 1u;
                with_p[cand_n] = 0u;
                for (int32_t i = (int32_t)cand_n - 1; i >= 0; i--) {
                    uint32_t sz = cands[i].size;
                    uint32_t rn = reach[i + 1];
                    uint32_t wn = with_p[i + 1];
                    reach[i] = (rn | (rn << sz)) & mask_lim;
                    with_p[i] = (wn | ((cands[i].is_bringer ? rn : wn) << sz)) & mask_lim;
                }

                uint32_t root_mask = needs_party ? with_p[0] : reach[0];
                if (!((root_mask >> remaining) & 1u)) continue;

                /* Greedy FIFO reconstruction from i = 0 */
                int32_t  found_pos[SH_LOBBY_MAX_SEATS];
                uint64_t found_seq[SH_LOBBY_MAX_SEATS];
                uint32_t found_cnt = 0;
                uint32_t slots = remaining;
                bool have = !needs_party;
                for (uint32_t i = 0; i < cand_n && slots > 0u; i++) {
                    uint32_t sz = cands[i].size;
                    if (sz > slots) continue;
                    bool now_have = have || (cands[i].is_bringer != 0u);
                    uint32_t next_mask = now_have ? reach[i + 1u] : with_p[i + 1u];
                    if ((next_mask >> (slots - sz)) & 1u) {
                        found_pos[found_cnt] = cands[i].pool_pos;
                        found_seq[found_cnt] = cands[i].sequence;
                        found_cnt++;
                        slots -= sz;
                        have = now_have;
                    }
                }
                if (slots != 0u) continue;

                /* Lexicographically earliest FIFO sequence tuple wins across option_keys */
                bool better = !has_best;
                if (!better) {
                    uint32_t lim = found_cnt < best_cnt ? found_cnt : best_cnt;
                    for (uint32_t i = 0; i < lim; i++) {
                        if (found_seq[i] != best_seq[i]) {
                            better = (found_seq[i] < best_seq[i]);
                            break;
                        }
                    }
                }
                if (better) {
                    has_best = true;
                    best_opt_key = option_key;
                    best_cnt = found_cnt;
                    memcpy(best_pos, found_pos, found_cnt * sizeof(int32_t));
                    memcpy(best_seq, found_seq, found_cnt * sizeof(uint64_t));
                }
            }

            if (!has_best) continue; /* Never split a party; older unfillable unit does not block later fits */

            int32_t offer_parties[SH_LOBBY_MAX_SEATS];
            uint8_t op_cnt = 0;
            offer_parties[op_cnt++] = lpidx;
            mm->pool_used[li] = 1u;
            if (leader_own >= 0 && mm->opt_key_live[leader_own] > 0u) mm->opt_key_live[leader_own]--;

            for (uint32_t i = 0; i < best_cnt; i++) {
                int32_t ppos = best_pos[i];
                mm->pool_used[ppos] = 1u;
                int32_t os = mm->party_own_slot[ppos];
                if (os >= 0 && mm->opt_key_live[os] > 0u) mm->opt_key_live[os]--;
                offer_parties[op_cnt++] = mm->pool_parties[ppos];
            }

            int32_t oidx = mm_create_offer(mm, &pk, best_opt_key, offer_parties, op_cnt, now_ms);
            if (oidx >= 0) {
                if (out_offer_idxs && created < max_out) out_offer_idxs[created] = oidx;
                created++;
            }
        }
    }

done_pump:
    return created;
}

SH_API ShLobbyErr sh_mm_accept(ShMatchmaker *mm, uint32_t session_id, uint32_t ticket_id, uint32_t offer_id,
                               int64_t now_ms, bool *out_all_accepted) {
    if (out_all_accepted) *out_all_accepted = false;
    if (!mm) return SH_LOBBY_ERR_BAD_MSG;
    if (mm->paused) return SH_LOBBY_ERR_MAINTENANCE;

    int32_t pidx = u32map_get(&mm->session_to_party, session_id);
    int32_t oidx = u32map_get(&mm->offer_id_map, offer_id);
    if (pidx < 0 || oidx < 0) return SH_LOBBY_ERR_BAD_TARGET;

    ShMmParty *p = &mm->parties[pidx];
    ShMmOffer *o = &mm->offers[oidx];
    if (!p->active || !o->active || p->offer_idx != oidx) return SH_LOBBY_ERR_BAD_TARGET;
    if (o->deadline_ms <= now_ms || p->expires_at_ms <= now_ms) return SH_LOBBY_ERR_BAD_TARGET;

    int32_t mslot = -1;
    for (uint8_t i = 0; i < p->size; i++) {
        if (p->member_session_ids[i] == session_id) {
            mslot = (int32_t)i;
            break;
        }
    }
    if (mslot < 0 || p->member_ticket_ids[mslot] != ticket_id) return SH_LOBBY_ERR_BAD_TARGET;

    if (!p->member_accepted[mslot]) {
        p->member_accepted[mslot] = 1u;
        o->accepted_count++;
    }
    if (out_all_accepted) *out_all_accepted = (o->accepted_count == o->required);
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_mm_set_allocation_pending(ShMatchmaker *mm, int32_t offer_idx, int64_t deadline_ms) {
    if (!mm || offer_idx < 0 || (uint32_t)offer_idx >= mm->offer_cap || !mm->offers[offer_idx].active) {
        return SH_LOBBY_ERR_NOT_FOUND;
    }
    ShMmOffer *o = &mm->offers[offer_idx];
    o->allocation_pending = 1u;
    if (deadline_ms > 0 && deadline_ms < o->deadline_ms) o->deadline_ms = deadline_ms;
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_mm_commit_offer(ShMatchmaker *mm, int32_t offer_idx) {
    if (!mm || offer_idx < 0 || (uint32_t)offer_idx >= mm->offer_cap || !mm->offers[offer_idx].active) {
        return SH_LOBBY_ERR_NOT_FOUND;
    }
    ShMmOffer *o = &mm->offers[offer_idx];
    int32_t pidxs[SH_LOBBY_MAX_SEATS];
    uint8_t pcnt = o->party_count;
    memcpy(pidxs, o->party_idxs, pcnt * sizeof(int32_t));
    mm_free_offer_slot(mm, offer_idx);
    for (uint8_t i = 0; i < pcnt; i++) {
        mm_free_party_slot(mm, pidxs[i], false);
    }
    return SH_LOBBY_OK;
}

SH_API uint32_t sh_mm_break_offer(ShMatchmaker *mm, int32_t offer_idx, uint32_t removed_party_mask,
                                  ShMmReason reason) {
    if (!mm || offer_idx < 0 || (uint32_t)offer_idx >= mm->offer_cap || !mm->offers[offer_idx].active) {
        return 0u;
    }
    ShMmOffer *o = &mm->offers[offer_idx];
    int32_t pidxs[SH_LOBBY_MAX_SEATS];
    uint8_t pcnt = o->party_count;
    memcpy(pidxs, o->party_idxs, pcnt * sizeof(int32_t));
    mm_free_offer_slot(mm, offer_idx);

    ShMmReason peer_r = mm_peer_reason(reason);
    uint32_t retained = 0u;
    for (uint8_t i = 0; i < pcnt; i++) {
        int32_t pidx = pidxs[i];
        ShMmParty *p = &mm->parties[pidx];
        if (!p->active) continue;
        p->offer_idx = -1;
        memset(p->member_accepted, 0, p->size);

        if ((removed_party_mask >> i) & 1u) {
            p->last_reason = (uint8_t)reason;
            mm_free_party_slot(mm, pidx, false);
        } else {
            /* Retain party in queue with original sequence, joined_at, expires_at & room */
            p->active_diff = p->diffs[0];
            p->active_required = p->caps[0];
            p->last_reason = (uint8_t)peer_r;
            mm_pop_adjust_party(mm, p, +1);
            retained++;
        }
    }
    return retained;
}

SH_API ShLobbyErr sh_mm_cancel(ShMatchmaker *mm, uint32_t session_id, uint32_t ticket_id, int64_t now_ms) {
    if (!mm) return SH_LOBBY_ERR_BAD_MSG;
    int32_t pidx = u32map_get(&mm->session_to_party, session_id);
    if (pidx < 0) return SH_LOBBY_OK;
    const ShMmParty *p = &mm->parties[pidx];
    bool match = false;
    for (uint8_t i = 0; i < p->size; i++) {
        if (p->member_session_ids[i] == session_id && p->member_ticket_ids[i] == ticket_id) {
            match = true;
            break;
        }
    }
    if (!match) return SH_LOBBY_ERR_BAD_TARGET;
    sh_mm_remove_session(mm, session_id, SH_MM_REASON_CANCELLED, now_ms);
    return SH_LOBBY_OK;
}

SH_API bool sh_mm_remove_session(ShMatchmaker *mm, uint32_t session_id, ShMmReason reason, int64_t now_ms) {
    if (!mm) return false;
    int32_t pidx = u32map_get(&mm->session_to_party, session_id);
    if (pidx < 0) return false;
    ShMmParty *p = &mm->parties[pidx];
    if (p->offer_idx >= 0) {
        int32_t oidx = p->offer_idx;
        const ShMmOffer *o = &mm->offers[oidx];
        uint32_t mask = 0u;
        for (uint8_t i = 0; i < o->party_count; i++) {
            if (o->party_idxs[i] == pidx) {
                mask |= (1u << i);
                break;
            }
        }
        sh_mm_break_offer(mm, oidx, mask, reason);
    } else {
        p->last_reason = (uint8_t)reason;
        mm_free_party_slot(mm, pidx, true);
    }
    sh_mm_pump_pools(mm, now_ms, NULL, 0u);
    return true;
}

SH_API uint32_t sh_mm_sweep(ShMatchmaker *mm, int64_t now_ms) {
    if (!mm) return 0u;
    uint32_t actions = 0u;
    bool alloc_expired = false;

    /* 1. Sweep expired / stale offers */
    uint32_t oi = 0u;
    while (oi < mm->active_offer_cnt) {
        int32_t oidx = mm->active_offers[oi];
        const ShMmOffer *o = &mm->offers[oidx];
        bool deadline_hit = (o->deadline_ms <= now_ms);
        bool pending_exp = (o->allocation_pending != 0u) && deadline_hit;
        uint32_t rem_mask = 0u;
        for (uint8_t i = 0; i < o->party_count; i++) {
            const ShMmParty *p = &mm->parties[o->party_idxs[i]];
            bool exp = (p->expires_at_ms <= now_ms);
            bool unconf = false;
            if (deadline_hit && !o->allocation_pending) {
                for (uint8_t m = 0; m < p->size; m++) {
                    if (!p->member_accepted[m]) {
                        unconf = true;
                        break;
                    }
                }
            }
            if (exp || unconf) rem_mask |= (1u << i);
        }
        if (rem_mask != 0u || pending_exp) {
            ShMmReason r = pending_exp ? SH_MM_REASON_ALLOCATION_TIMEOUT
                         : deadline_hit ? SH_MM_REASON_CONFIRMATION_TIMEOUT
                         : SH_MM_REASON_EXPIRED;
            sh_mm_break_offer(mm, oidx, rem_mask, r);
            if (pending_exp) alloc_expired = true;
            actions++;
            /* active_offers shrunk in-place; do not increment oi */
        } else {
            oi++;
        }
    }

    /* 2. Sweep expired waiting parties */
    uint32_t pi = 0u;
    while (pi < mm->active_party_cnt) {
        int32_t pidx = mm->active_parties[pi];
        ShMmParty *p = &mm->parties[pidx];
        if (p->offer_idx < 0 && p->expires_at_ms <= now_ms) {
            p->last_reason = SH_MM_REASON_EXPIRED;
            mm_free_party_slot(mm, pidx, true);
            actions++;
        } else {
            pi++;
        }
    }

    if (actions > 0u && !alloc_expired) {
        sh_mm_pump_pools(mm, now_ms, NULL, 0u);
    }
    return actions;
}

SH_API uint32_t sh_mm_waiting_population(const ShMatchmaker *mm, uint32_t matchmaking_ver,
                                         uint32_t version_hash, uint8_t difficulty, uint8_t required) {
    if (!mm) return 0u;
    PopKey pk = {
        .matchmaking_ver = matchmaking_ver,
        .version_hash = version_hash,
        .difficulty = difficulty,
        .required = required
    };
    return popmap_get(&mm->waiting_pop, pk);
}

SH_API uint32_t sh_mm_entry_count(const ShMatchmaker *mm) { return mm ? mm->entry_count : 0u; }
SH_API uint32_t sh_mm_party_count(const ShMatchmaker *mm) { return mm ? mm->party_count : 0u; }
SH_API uint32_t sh_mm_offer_count(const ShMatchmaker *mm) { return mm ? mm->offer_count : 0u; }

SH_API int32_t sh_mm_find_party_by_session(const ShMatchmaker *mm, uint32_t session_id) {
    if (!mm || session_id == 0u) return -1;
    return u32map_get(&mm->session_to_party, session_id);
}

SH_API const ShMmParty *sh_mm_get_party(const ShMatchmaker *mm, int32_t party_idx) {
    if (!mm || party_idx < 0 || (uint32_t)party_idx >= mm->party_cap || !mm->parties[party_idx].active) {
        return NULL;
    }
    return &mm->parties[party_idx];
}

SH_API const ShMmOffer *sh_mm_get_offer(const ShMatchmaker *mm, int32_t offer_idx) {
    if (!mm || offer_idx < 0 || (uint32_t)offer_idx >= mm->offer_cap || !mm->offers[offer_idx].active) {
        return NULL;
    }
    return &mm->offers[offer_idx];
}

/* =========================================================================
 * Part C: Exact Cluster Node Directory (ShClusterDir)
 * ========================================================================= */

typedef struct CdirNode {
    char     node_id[SH_CDIR_ID_MAX];
    char     generation[SH_CDIR_ID_MAX];
    char     build[SH_CDIR_ID_MAX];
    uint32_t protocol;
    uint32_t capacity;
    uint32_t matches;
    uint32_t prepared;
    uint32_t committed;
    uint64_t selected_at;
    int64_t  heartbeat_at_ms;
    uint8_t  ready;
    uint8_t  version_host_limit;
    uint8_t  version_count;
    uint32_t versions[SH_CDIR_MAX_VERSIONS];
    uint8_t  host_count;
    uint32_t host_ver[SH_CDIR_MAX_VERSIONS];
    uint32_t host_matches[SH_CDIR_MAX_VERSIONS];
    uint8_t  assigned_ver_count;
    uint32_t assigned_ver[SH_CDIR_MAX_VERSIONS];
    uint32_t assigned_cnt[SH_CDIR_MAX_VERSIONS];
    uint8_t  active;
} CdirNode;

typedef struct CdirAssign {
    char      assignment_id[SH_CDIR_ID_MAX];
    char      node_id[SH_CDIR_ID_MAX];
    char      generation[SH_CDIR_ID_MAX];
    char      build[SH_CDIR_ID_MAX];
    int32_t   node_idx;
    int32_t   pending_slot;
    uint32_t  room_code_key;
    uint32_t  protocol;
    uint32_t  exp_flags;
    uint32_t  version_hash;
    uint16_t  enemy_hp_mul_x100;
    uint16_t  enemy_atk_mul_x100;
    int64_t   created_at_ms;
    int64_t   expires_at_ms;
    uint8_t   mode;
    uint8_t   capacity;
    uint8_t   state;
    uint8_t   session_count;
    uint32_t  session_ids[SH_LOBBY_MAX_SEATS];
    uint32_t *spectators;
    uint32_t  spectator_count;
    uint32_t  spectator_cap;
    uint8_t   active;
} CdirAssign;

typedef struct CdirTombstone {
    char    assignment_id[SH_CDIR_ID_MAX];
    int64_t until_ms;
    int32_t active_slot;
    uint8_t active;
} CdirTombstone;

typedef struct CdirStrSlot {
    uint64_t hash;
    int32_t  idx;
    uint8_t  used;
} CdirStrSlot;

typedef struct CdirStrMap {
    CdirStrSlot *slots;
    uint32_t     cap;
    uint32_t     count;
} CdirStrMap;

static bool cstrmap_init(CdirStrMap *m, uint32_t cap_hint) {
    uint32_t cap = sh_next_pow2(cap_hint);
    m->slots = (CdirStrSlot *)calloc(cap, sizeof(CdirStrSlot));
    if (!m->slots) return false;
    m->cap = cap;
    m->count = 0;
    return true;
}

static void cstrmap_free(CdirStrMap *m) {
    free(m->slots);
    m->slots = NULL;
    m->cap = 0;
    m->count = 0;
}

static bool cstrmap_grow(CdirStrMap *m) {
    uint32_t ncap = m->cap ? (m->cap << 1) : 64u;
    CdirStrSlot *ns = (CdirStrSlot *)calloc(ncap, sizeof(CdirStrSlot));
    if (!ns) return false;
    uint32_t mask = ncap - 1u;
    for (uint32_t i = 0; i < m->cap; i++) {
        if (!m->slots[i].used) continue;
        uint32_t pos = (uint32_t)(m->slots[i].hash & mask);
        while (ns[pos].used) pos = (pos + 1u) & mask;
        ns[pos] = m->slots[i];
    }
    free(m->slots);
    m->slots = ns;
    m->cap = ncap;
    return true;
}

static void cstrmap_del_pos(CdirStrMap *m, uint32_t pos) {
    uint32_t mask = m->cap - 1u;
    uint32_t hole = pos;
    uint32_t scan = (hole + 1u) & mask;
    while (m->slots[scan].used) {
        uint32_t ideal = (uint32_t)(m->slots[scan].hash & mask);
        if (((hole - ideal) & mask) < ((scan - ideal) & mask)) {
            m->slots[hole] = m->slots[scan];
            hole = scan;
        }
        scan = (scan + 1u) & mask;
    }
    m->slots[hole].used = 0u;
    m->count--;
}

struct ShClusterDir {
    int64_t        heartbeat_ms;
    int64_t        prepare_ms;
    int64_t        tombstone_ms;
    uint64_t       sequence;
    int64_t        min_pending_exp_ms;
    int64_t        min_tomb_until_ms;

    CdirNode      *nodes;
    uint32_t       node_cap;
    uint32_t       node_count;

    CdirAssign    *assigns;
    uint32_t       assign_cap;
    int32_t       *assign_free;
    uint32_t       assign_free_cnt;
    int32_t       *pending_list;
    uint32_t       pending_cnt;
    uint32_t       pending_cap;
    CdirStrMap     assign_map;

    CdirTombstone *tombs;
    uint32_t       tomb_cap;
    int32_t       *tomb_free;
    uint32_t       tomb_free_cnt;
    int32_t       *tomb_active;
    uint32_t       tomb_active_cnt;
    CdirStrMap     tomb_map;

    U32Map         room_map;    /* room_code_key -> assign_idx */
    U32Map         session_map; /* session_id -> assign_idx */
};

static bool cdir_grow_assigns(ShClusterDir *dir, uint32_t ncap) {
    CdirAssign *na = (CdirAssign *)realloc(dir->assigns, (size_t)ncap * sizeof(CdirAssign));
    if (!na) return false;
    dir->assigns = na;
    int32_t *nf = (int32_t *)realloc(dir->assign_free, (size_t)ncap * sizeof(int32_t));
    if (!nf) return false;
    dir->assign_free = nf;
    int32_t *np = (int32_t *)realloc(dir->pending_list, (size_t)ncap * sizeof(int32_t));
    if (!np) return false;
    dir->pending_list = np;
    dir->pending_cap = ncap;
    for (uint32_t i = dir->assign_cap; i < ncap; i++) {
        memset(&dir->assigns[i], 0, sizeof(CdirAssign));
        dir->assigns[i].pending_slot = -1;
    }
    for (uint32_t i = ncap; i > dir->assign_cap; i--) {
        dir->assign_free[dir->assign_free_cnt++] = (int32_t)(i - 1u);
    }
    dir->assign_cap = ncap;
    return true;
}

static bool cdir_grow_tombs(ShClusterDir *dir, uint32_t ncap) {
    CdirTombstone *nt = (CdirTombstone *)realloc(dir->tombs, (size_t)ncap * sizeof(CdirTombstone));
    if (!nt) return false;
    dir->tombs = nt;
    int32_t *nf = (int32_t *)realloc(dir->tomb_free, (size_t)ncap * sizeof(int32_t));
    if (!nf) return false;
    dir->tomb_free = nf;
    int32_t *na = (int32_t *)realloc(dir->tomb_active, (size_t)ncap * sizeof(int32_t));
    if (!na) return false;
    dir->tomb_active = na;
    for (uint32_t i = dir->tomb_cap; i < ncap; i++) {
        memset(&dir->tombs[i], 0, sizeof(CdirTombstone));
        dir->tombs[i].active_slot = -1;
    }
    for (uint32_t i = ncap; i > dir->tomb_cap; i--) {
        dir->tomb_free[dir->tomb_free_cnt++] = (int32_t)(i - 1u);
    }
    dir->tomb_cap = ncap;
    return true;
}

SH_API ShClusterDir *sh_cdir_create(const ShClusterDirConfig *cfg) {
    ShClusterDir *dir = (ShClusterDir *)calloc(1, sizeof(ShClusterDir));
    if (!dir) return NULL;
    dir->heartbeat_ms = (cfg && cfg->heartbeat_ms > 0) ? cfg->heartbeat_ms : SH_CDIR_HEARTBEAT_MS;
    dir->prepare_ms = (cfg && cfg->prepare_ms > 0) ? cfg->prepare_ms : SH_CDIR_PREPARE_MS;
    dir->tombstone_ms = (cfg && cfg->tombstone_ms > 0) ? cfg->tombstone_ms : SH_CDIR_TOMBSTONE_MS;
    dir->min_pending_exp_ms = INT64_MAX;
    dir->min_tomb_until_ms = INT64_MAX;

    if (!u32map_init(&dir->room_map, 128u) ||
        !u32map_init(&dir->session_map, 512u) ||
        !cstrmap_init(&dir->assign_map, 256u) ||
        !cstrmap_init(&dir->tomb_map, 256u) ||
        !cdir_grow_assigns(dir, 128u) ||
        !cdir_grow_tombs(dir, 128u)) {
        sh_cdir_destroy(dir);
        return NULL;
    }
    return dir;
}

SH_API void sh_cdir_destroy(ShClusterDir *dir) {
    if (!dir) return;
    if (dir->assigns) {
        for (uint32_t i = 0; i < dir->assign_cap; i++) free(dir->assigns[i].spectators);
    }
    free(dir->nodes);
    free(dir->assigns);
    free(dir->assign_free);
    free(dir->pending_list);
    free(dir->tombs);
    free(dir->tomb_free);
    free(dir->tomb_active);
    cstrmap_free(&dir->assign_map);
    cstrmap_free(&dir->tomb_map);
    u32map_free(&dir->room_map);
    u32map_free(&dir->session_map);
    free(dir);
}

static int32_t cdir_find_node(const ShClusterDir *dir, const char *node_id) {
    if (!node_id) return -1;
    for (uint32_t i = 0; i < dir->node_count; i++) {
        if (dir->nodes[i].active && strcmp(dir->nodes[i].node_id, node_id) == 0) return (int32_t)i;
    }
    return -1;
}

static int32_t cdir_find_assign(const ShClusterDir *dir, const char *assignment_id) {
    if (!assignment_id || dir->assign_map.count == 0u) return -1;
    uint64_t h = sh_fnv1a_str(assignment_id);
    uint32_t mask = dir->assign_map.cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (dir->assign_map.slots[pos].used) {
        if (dir->assign_map.slots[pos].hash == h) {
            int32_t idx = dir->assign_map.slots[pos].idx;
            if (strcmp(dir->assigns[idx].assignment_id, assignment_id) == 0) return idx;
        }
        pos = (pos + 1u) & mask;
    }
    return -1;
}

static void cdir_assign_map_put(ShClusterDir *dir, const char *assignment_id, int32_t aidx) {
    if ((dir->assign_map.count + 1u) * 10u >= dir->assign_map.cap * 7u) {
        if (!cstrmap_grow(&dir->assign_map)) return;
    }
    uint64_t h = sh_fnv1a_str(assignment_id);
    uint32_t mask = dir->assign_map.cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (dir->assign_map.slots[pos].used) {
        if (dir->assign_map.slots[pos].hash == h &&
            strcmp(dir->assigns[dir->assign_map.slots[pos].idx].assignment_id, assignment_id) == 0) {
            dir->assign_map.slots[pos].idx = aidx;
            return;
        }
        pos = (pos + 1u) & mask;
    }
    dir->assign_map.slots[pos] = (CdirStrSlot){ .hash = h, .idx = aidx, .used = 1u };
    dir->assign_map.count++;
}

static void cdir_assign_map_del(ShClusterDir *dir, const char *assignment_id) {
    if (dir->assign_map.count == 0u) return;
    uint64_t h = sh_fnv1a_str(assignment_id);
    uint32_t mask = dir->assign_map.cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (dir->assign_map.slots[pos].used) {
        if (dir->assign_map.slots[pos].hash == h &&
            strcmp(dir->assigns[dir->assign_map.slots[pos].idx].assignment_id, assignment_id) == 0) {
            cstrmap_del_pos(&dir->assign_map, pos);
            return;
        }
        pos = (pos + 1u) & mask;
    }
}

static void cdir_pending_add(ShClusterDir *dir, int32_t aidx) {
    CdirAssign *a = &dir->assigns[aidx];
    a->pending_slot = (int32_t)dir->pending_cnt;
    dir->pending_list[dir->pending_cnt++] = aidx;
    if (a->expires_at_ms < dir->min_pending_exp_ms) dir->min_pending_exp_ms = a->expires_at_ms;
}

static void cdir_pending_remove(ShClusterDir *dir, int32_t aidx) {
    CdirAssign *a = &dir->assigns[aidx];
    if (a->pending_slot < 0) return;
    uint32_t slot = (uint32_t)a->pending_slot;
    uint32_t last = dir->pending_cnt - 1u;
    if (slot != last) {
        int32_t moved = dir->pending_list[last];
        dir->pending_list[slot] = moved;
        dir->assigns[moved].pending_slot = (int32_t)slot;
    }
    dir->pending_cnt--;
    a->pending_slot = -1;
    if (dir->pending_cnt == 0u) dir->min_pending_exp_ms = INT64_MAX;
}

static bool cdir_is_tombstoned(const ShClusterDir *dir, const char *assignment_id) {
    if (!assignment_id || dir->tomb_map.count == 0u) return false;
    uint64_t h = sh_fnv1a_str(assignment_id);
    uint32_t mask = dir->tomb_map.cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (dir->tomb_map.slots[pos].used) {
        if (dir->tomb_map.slots[pos].hash == h) {
            int32_t idx = dir->tomb_map.slots[pos].idx;
            if (strcmp(dir->tombs[idx].assignment_id, assignment_id) == 0) return true;
        }
        pos = (pos + 1u) & mask;
    }
    return false;
}

static void cdir_tomb_del_slot(ShClusterDir *dir, int32_t tidx) {
    CdirTombstone *t = &dir->tombs[tidx];
    if (!t->active) return;
    uint64_t h = sh_fnv1a_str(t->assignment_id);
    uint32_t mask = dir->tomb_map.cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (dir->tomb_map.slots[pos].used) {
        if (dir->tomb_map.slots[pos].hash == h && dir->tomb_map.slots[pos].idx == tidx) {
            cstrmap_del_pos(&dir->tomb_map, pos);
            break;
        }
        pos = (pos + 1u) & mask;
    }
    uint32_t aslot = (uint32_t)t->active_slot;
    uint32_t last = dir->tomb_active_cnt - 1u;
    if (aslot != last) {
        int32_t moved = dir->tomb_active[last];
        dir->tomb_active[aslot] = moved;
        dir->tombs[moved].active_slot = (int32_t)aslot;
    }
    dir->tomb_active_cnt--;
    t->active_slot = -1;
    t->active = 0u;
    dir->tomb_free[dir->tomb_free_cnt++] = tidx;
    if (dir->tomb_active_cnt == 0u) dir->min_tomb_until_ms = INT64_MAX;
}

static void cdir_add_tombstone(ShClusterDir *dir, const char *assignment_id, int64_t until_ms) {
    uint64_t h = sh_fnv1a_str(assignment_id);
    if (dir->tomb_map.count > 0u) {
        uint32_t mask = dir->tomb_map.cap - 1u;
        uint32_t pos = (uint32_t)(h & mask);
        while (dir->tomb_map.slots[pos].used) {
            if (dir->tomb_map.slots[pos].hash == h) {
                int32_t idx = dir->tomb_map.slots[pos].idx;
                if (strcmp(dir->tombs[idx].assignment_id, assignment_id) == 0) {
                    dir->tombs[idx].until_ms = until_ms;
                    if (until_ms < dir->min_tomb_until_ms) dir->min_tomb_until_ms = until_ms;
                    return;
                }
            }
            pos = (pos + 1u) & mask;
        }
    }
    if (dir->tomb_free_cnt == 0u) {
        uint32_t ncap = dir->tomb_cap ? (dir->tomb_cap << 1) : 128u;
        if (!cdir_grow_tombs(dir, ncap)) return;
    }
    if ((dir->tomb_map.count + 1u) * 10u >= dir->tomb_map.cap * 7u) {
        if (!cstrmap_grow(&dir->tomb_map)) return;
    }
    int32_t tidx = dir->tomb_free[--dir->tomb_free_cnt];
    CdirTombstone *t = &dir->tombs[tidx];
    sh_strlcpy_safe(t->assignment_id, SH_CDIR_ID_MAX, assignment_id);
    t->until_ms = until_ms;
    t->active_slot = (int32_t)dir->tomb_active_cnt;
    t->active = 1u;
    dir->tomb_active[dir->tomb_active_cnt++] = tidx;

    uint32_t mask = dir->tomb_map.cap - 1u;
    uint32_t pos = (uint32_t)(h & mask);
    while (dir->tomb_map.slots[pos].used) pos = (pos + 1u) & mask;
    dir->tomb_map.slots[pos] = (CdirStrSlot){ .hash = h, .idx = tidx, .used = 1u };
    dir->tomb_map.count++;
    if (until_ms < dir->min_tomb_until_ms) dir->min_tomb_until_ms = until_ms;
}

static uint8_t cdir_busy_versions(const CdirNode *n, uint32_t out[SH_CDIR_MAX_VERSIONS * 2]) {
    uint8_t cnt = 0;
    for (uint8_t i = 0; i < n->host_count; i++) {
        if (n->host_matches[i] == 0u) continue;
        uint32_t v = n->host_ver[i];
        bool dup = false;
        for (uint8_t j = 0; j < cnt; j++) if (out[j] == v) { dup = true; break; }
        if (!dup) out[cnt++] = v;
    }
    for (uint8_t i = 0; i < n->assigned_ver_count; i++) {
        if (n->assigned_cnt[i] == 0u) continue;
        uint32_t v = n->assigned_ver[i];
        bool dup = false;
        for (uint8_t j = 0; j < cnt; j++) if (out[j] == v) { dup = true; break; }
        if (!dup) out[cnt++] = v;
    }
    return cnt;
}

static bool cdir_node_has_version(const CdirNode *n, uint32_t v) {
    for (uint8_t i = 0; i < n->version_count; i++) {
        if (n->versions[i] == v) return true;
    }
    return false;
}

static void cdir_node_adjust_assigned_ver(CdirNode *n, uint32_t v, int32_t delta) {
    if (v == 0u) return;
    for (uint8_t i = 0; i < n->assigned_ver_count; i++) {
        if (n->assigned_ver[i] == v) {
            int64_t nv = (int64_t)n->assigned_cnt[i] + delta;
            if (nv <= 0) {
                n->assigned_ver[i] = n->assigned_ver[n->assigned_ver_count - 1u];
                n->assigned_cnt[i] = n->assigned_cnt[n->assigned_ver_count - 1u];
                n->assigned_ver_count--;
            } else {
                n->assigned_cnt[i] = (uint32_t)nv;
            }
            return;
        }
    }
    if (delta > 0 && n->assigned_ver_count < SH_CDIR_MAX_VERSIONS) {
        n->assigned_ver[n->assigned_ver_count] = v;
        n->assigned_cnt[n->assigned_ver_count] = (uint32_t)delta;
        n->assigned_ver_count++;
    }
}

static inline uint32_t cdir_calc_load(const CdirNode *n) {
    uint32_t base = (n->committed > n->matches) ? n->committed : n->matches;
    return base + n->prepared;
}

static bool cdir_usable(const ShClusterDir *dir, const CdirNode *n, const char *build,
                        uint32_t protocol, int64_t now_ms) {
    return n->active && n->ready &&
           strcmp(n->build, build) == 0 &&
           n->protocol == protocol &&
           n->heartbeat_at_ms != INT64_MIN &&
           now_ms >= n->heartbeat_at_ms &&
           (now_ms - n->heartbeat_at_ms) < dir->heartbeat_ms;
}

static bool cdir_owner_available(const ShClusterDir *dir, const CdirAssign *a) {
    if (a->node_idx < 0 || (uint32_t)a->node_idx >= dir->node_count) return false;
    const CdirNode *n = &dir->nodes[a->node_idx];
    return n->active && strcmp(n->generation, a->generation) == 0;
}

static void cdir_fill_view(const ShClusterDir *dir, const CdirAssign *a, ShClusterAssignment *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    sh_strlcpy_safe(out->assignment_id, SH_CDIR_ID_MAX, a->assignment_id);
    sh_strlcpy_safe(out->node_id, SH_CDIR_ID_MAX, a->node_id);
    sh_strlcpy_safe(out->generation, SH_CDIR_ID_MAX, a->generation);
    sh_strlcpy_safe(out->build, SH_CDIR_ID_MAX, a->build);
    out->room_code_key = a->room_code_key;
    out->protocol = a->protocol;
    out->exp_flags = a->exp_flags;
    out->version_hash = a->version_hash;
    out->enemy_hp_mul_x100 = a->enemy_hp_mul_x100;
    out->enemy_atk_mul_x100 = a->enemy_atk_mul_x100;
    out->created_at_ms = a->created_at_ms;
    out->expires_at_ms = a->expires_at_ms;
    out->mode = a->mode;
    out->capacity = a->capacity;
    out->state = a->state;
    out->session_count = a->session_count;
    memcpy(out->session_ids, a->session_ids, (size_t)a->session_count * sizeof(uint32_t));
    out->owner_available = cdir_owner_available(dir, a) ? 1u : 0u;
}

static void cdir_remove_assign(ShClusterDir *dir, int32_t aidx, int64_t now_ms) {
    CdirAssign *a = &dir->assigns[aidx];
    if (!a->active) return;

    if (a->node_idx >= 0 && (uint32_t)a->node_idx < dir->node_count) {
        CdirNode *n = &dir->nodes[a->node_idx];
        if (n->active && strcmp(n->generation, a->generation) == 0) {
            if (a->state == SH_CDIR_PREPARED) {
                if (n->prepared > 0u) n->prepared--;
            } else {
                if (n->committed > 0u) n->committed--;
            }
            cdir_node_adjust_assigned_ver(n, a->version_hash, -1);
        }
    }

    if (u32map_get(&dir->room_map, a->room_code_key) == aidx) {
        u32map_del(&dir->room_map, a->room_code_key);
    }
    for (uint8_t i = 0; i < a->session_count; i++) {
        if (u32map_get(&dir->session_map, a->session_ids[i]) == aidx) {
            u32map_del(&dir->session_map, a->session_ids[i]);
        }
    }
    for (uint32_t i = 0; i < a->spectator_count; i++) {
        if (u32map_get(&dir->session_map, a->spectators[i]) == aidx) {
            u32map_del(&dir->session_map, a->spectators[i]);
        }
    }
    cdir_pending_remove(dir, aidx);
    cdir_assign_map_del(dir, a->assignment_id);
    cdir_add_tombstone(dir, a->assignment_id, now_ms + dir->tombstone_ms);
    free(a->spectators);
    a->spectators = NULL;
    a->spectator_count = 0u;
    a->spectator_cap = 0u;
    a->active = 0u;
    dir->assign_free[dir->assign_free_cnt++] = aidx;
}

SH_API ShLobbyErr sh_cdir_register(ShClusterDir *dir, const ShClusterNodeReg *reg, int64_t now_ms) {
    if (!dir || !reg || !reg->node_id || !reg->node_id[0] ||
        !reg->generation || !reg->generation[0] || !reg->build || !reg->build[0] ||
        reg->protocol == 0u) {
        return SH_LOBBY_ERR_BAD_MSG;
    }
    int32_t idx = cdir_find_node(dir, reg->node_id);
    if (idx >= 0) {
        CdirNode *prev = &dir->nodes[idx];
        if (strcmp(prev->generation, reg->generation) == 0) {
            if (strcmp(prev->build, reg->build) != 0 ||
                prev->protocol != reg->protocol ||
                prev->capacity != reg->capacity) {
                return SH_LOBBY_ERR_NODE_CONFLICT;
            }
            return SH_LOBBY_OK;
        }
        /* New generation: abort prepared assignments of old generation; committed stay identifiable */
        uint32_t pi = 0u;
        while (pi < dir->pending_cnt) {
            int32_t aidx = dir->pending_list[pi];
            CdirAssign *a = &dir->assigns[aidx];
            if (a->active && a->node_idx == idx && a->state == SH_CDIR_PREPARED &&
                strcmp(a->generation, reg->generation) != 0) {
                cdir_remove_assign(dir, aidx, now_ms);
            } else {
                pi++;
            }
        }
        memset(prev, 0, sizeof(CdirNode));
        sh_strlcpy_safe(prev->node_id, SH_CDIR_ID_MAX, reg->node_id);
        sh_strlcpy_safe(prev->generation, SH_CDIR_ID_MAX, reg->generation);
        sh_strlcpy_safe(prev->build, SH_CDIR_ID_MAX, reg->build);
        prev->protocol = reg->protocol;
        prev->capacity = reg->capacity;
        prev->heartbeat_at_ms = INT64_MIN;
        prev->active = 1u;
        return SH_LOBBY_OK;
    }

    if (dir->node_count >= dir->node_cap) {
        uint32_t ncap = dir->node_cap ? (dir->node_cap << 1) : 16u;
        CdirNode *nn = (CdirNode *)realloc(dir->nodes, (size_t)ncap * sizeof(CdirNode));
        if (!nn) return SH_LOBBY_ERR_OOM;
        dir->nodes = nn;
        dir->node_cap = ncap;
    }
    CdirNode *n = &dir->nodes[dir->node_count++];
    memset(n, 0, sizeof(CdirNode));
    sh_strlcpy_safe(n->node_id, SH_CDIR_ID_MAX, reg->node_id);
    sh_strlcpy_safe(n->generation, SH_CDIR_ID_MAX, reg->generation);
    sh_strlcpy_safe(n->build, SH_CDIR_ID_MAX, reg->build);
    n->protocol = reg->protocol;
    n->capacity = reg->capacity;
    n->heartbeat_at_ms = INT64_MIN;
    n->active = 1u;
    return SH_LOBBY_OK;
}

SH_API bool sh_cdir_heartbeat(ShClusterDir *dir, const char *node_id, const ShClusterHeartbeat *hb, int64_t now_ms) {
    if (!dir || !node_id || !hb || !hb->generation) return false;
    int32_t idx = cdir_find_node(dir, node_id);
    if (idx < 0) return false;
    CdirNode *n = &dir->nodes[idx];
    if (strcmp(n->generation, hb->generation) != 0) return false;

    n->ready = hb->ready ? 1u : 0u;
    n->matches = hb->matches;
    n->heartbeat_at_ms = now_ms;
    n->version_host_limit = hb->version_host_limit > SH_CDIR_MAX_VERSIONS
                          ? SH_CDIR_MAX_VERSIONS : hb->version_host_limit;
    uint8_t vc = (hb->versions && hb->version_count > 0u)
               ? (hb->version_count > SH_CDIR_MAX_VERSIONS ? SH_CDIR_MAX_VERSIONS : hb->version_count)
               : 0u;
    n->version_count = vc;
    for (uint8_t i = 0; i < vc; i++) n->versions[i] = hb->versions[i];

    uint8_t hc = (hb->host_versions && hb->host_matches && hb->host_count > 0u)
               ? (hb->host_count > SH_CDIR_MAX_VERSIONS ? SH_CDIR_MAX_VERSIONS : hb->host_count)
               : 0u;
    n->host_count = hc;
    for (uint8_t i = 0; i < hc; i++) {
        n->host_ver[i] = hb->host_versions[i];
        n->host_matches[i] = hb->host_matches[i];
    }
    return true;
}

SH_API bool sh_cdir_disable(ShClusterDir *dir, const char *node_id) {
    if (!dir || !node_id) return false;
    int32_t idx = cdir_find_node(dir, node_id);
    if (idx < 0) return false;
    dir->nodes[idx].ready = 0u;
    return true;
}

SH_API ShLobbyErr sh_cdir_prepare(ShClusterDir *dir, const ShClusterPrepareReq *req, int64_t now_ms,
                                  ShClusterAssignment *out_view) {
    if (!dir || !req || !req->assignment_id || !req->assignment_id[0] ||
        !req->build || !req->build[0] || req->room_code_key == 0u || req->protocol == 0u ||
        !req->session_ids || req->session_count == 0u || req->session_count > SH_LOBBY_MAX_SEATS) {
        return SH_LOBBY_ERR_BAD_MSG;
    }
    uint8_t cap = req->capacity ? req->capacity : (req->mode == SH_ROOM_SOLO ? 1u : SH_LOBBY_DEFAULT_CAPACITY);
    if (!sh_exp_valid_capacity(req->mode, cap) || req->session_count > cap ||
        !sh_exp_valid_multiplier(req->enemy_hp_mul_x100) ||
        !sh_exp_valid_multiplier(req->enemy_atk_mul_x100)) {
        return SH_LOBBY_ERR_BAD_MSG;
    }

    uint32_t claimed_count = 0;
    for (uint8_t i = 0; i < req->session_count; i++) {
        if (req->session_ids[i] == 0u) return SH_LOBBY_ERR_BAD_MSG;
        for (uint8_t j = 0; j < i; j++) {
            if (req->session_ids[j] == req->session_ids[i]) return SH_LOBBY_ERR_BAD_MSG;
        }
        if (!((req->departed_mask >> i) & 1u)) claimed_count++;
    }
    if (claimed_count == 0u) return SH_LOBBY_ERR_BAD_MSG;

    sh_cdir_sweep(dir, now_ms);

    uint32_t cf = sh_exp_canonicalize(req->exp_flags, req->mode, cap);
    uint16_t hp = norm_mul(req->enemy_hp_mul_x100);
    uint16_t atk = norm_mul(req->enemy_atk_mul_x100);

    int32_t prev_idx = cdir_find_assign(dir, req->assignment_id);
    if (prev_idx >= 0) {
        const CdirAssign *prev = &dir->assigns[prev_idx];
        bool same_members = (prev->session_count == req->session_count) &&
                            (memcmp(prev->session_ids, req->session_ids,
                                    (size_t)req->session_count * sizeof(uint32_t)) == 0);
        if (prev->room_code_key != req->room_code_key ||
            strcmp(prev->build, req->build) != 0 ||
            prev->protocol != req->protocol ||
            prev->mode != req->mode ||
            prev->capacity != cap ||
            prev->exp_flags != cf ||
            prev->enemy_hp_mul_x100 != hp ||
            prev->enemy_atk_mul_x100 != atk ||
            !same_members) {
            return SH_LOBBY_ERR_ASSIGNMENT_CONFLICT;
        }
        cdir_fill_view(dir, prev, out_view);
        return SH_LOBBY_OK;
    }

    if (cdir_is_tombstoned(dir, req->assignment_id)) return SH_LOBBY_ERR_STALE_ASSIGNMENT;
    if (u32map_get(&dir->room_map, req->room_code_key) >= 0) return SH_LOBBY_ERR_ROOM_BUSY;
    for (uint8_t i = 0; i < req->session_count; i++) {
        if ((req->departed_mask >> i) & 1u) continue;
        if (u32map_get(&dir->session_map, req->session_ids[i]) >= 0) {
            return SH_LOBBY_ERR_SESSION_BUSY;
        }
    }

    /* Select best node: score ASC, selected_at ASC (LRU), strcmp(node_id) ASC */
    int32_t best_idx = -1;
    uint32_t best_score = UINT32_MAX;
    bool pinned = (req->pin_node_id != NULL && req->pin_node_id[0] != '\0');

    for (uint32_t i = 0; i < dir->node_count; i++) {
        const CdirNode *n = &dir->nodes[i];
        if (!cdir_usable(dir, n, req->build, req->protocol, now_ms)) continue;
        if (pinned && strcmp(n->node_id, req->pin_node_id) != 0) continue;

        uint32_t busy[SH_CDIR_MAX_VERSIONS * 2];
        uint8_t busy_cnt = cdir_busy_versions(n, busy);
        bool has_ver = false;
        if (req->version_hash != 0u) {
            for (uint8_t j = 0; j < busy_cnt; j++) {
                if (busy[j] == req->version_hash) {
                    has_ver = true;
                    break;
                }
            }
            if (!pinned) {
                if (!cdir_node_has_version(n, req->version_hash)) continue;
                if (!has_ver && busy_cnt >= n->version_host_limit) continue;
            }
        }

        uint32_t load = cdir_calc_load(n);
        if (!pinned && n->capacity > 0u && load >= n->capacity) continue;

        uint32_t penalty = (req->version_hash == 0u)
                         ? (SH_CDIR_VERSION_WEIGHT * (uint32_t)busy_cnt)
                         : (has_ver ? 0u : SH_CDIR_VERSION_WEIGHT);
        uint32_t score = load + penalty;

        bool better = false;
        if (best_idx < 0) {
            better = true;
        } else {
            const CdirNode *bn = &dir->nodes[best_idx];
            if (score != best_score) {
                better = (score < best_score);
            } else if (n->selected_at != bn->selected_at) {
                better = (n->selected_at < bn->selected_at);
            } else {
                better = (strcmp(n->node_id, bn->node_id) < 0);
            }
        }
        if (better) {
            best_idx = (int32_t)i;
            best_score = score;
        }
    }

    if (best_idx < 0) return SH_LOBBY_ERR_NO_NODE;

    if (dir->assign_free_cnt == 0u) {
        uint32_t ncap = dir->assign_cap ? (dir->assign_cap << 1) : 128u;
        if (!cdir_grow_assigns(dir, ncap)) return SH_LOBBY_ERR_OOM;
    }

    int32_t aidx = dir->assign_free[--dir->assign_free_cnt];
    CdirNode *node = &dir->nodes[best_idx];
    CdirAssign *a = &dir->assigns[aidx];
    memset(a, 0, sizeof(CdirAssign));
    sh_strlcpy_safe(a->assignment_id, SH_CDIR_ID_MAX, req->assignment_id);
    sh_strlcpy_safe(a->node_id, SH_CDIR_ID_MAX, node->node_id);
    sh_strlcpy_safe(a->generation, SH_CDIR_ID_MAX, node->generation);
    sh_strlcpy_safe(a->build, SH_CDIR_ID_MAX, req->build);
    a->node_idx = best_idx;
    a->room_code_key = req->room_code_key;
    a->protocol = req->protocol;
    a->mode = req->mode;
    a->capacity = cap;
    a->exp_flags = cf;
    a->enemy_hp_mul_x100 = hp;
    a->enemy_atk_mul_x100 = atk;
    a->version_hash = req->version_hash;
    a->state = SH_CDIR_PREPARED;
    a->created_at_ms = now_ms;
    a->expires_at_ms = now_ms + dir->prepare_ms;
    a->session_count = req->session_count;
    memcpy(a->session_ids, req->session_ids, (size_t)req->session_count * sizeof(uint32_t));
    a->pending_slot = -1;
    a->active = 1u;

    node->selected_at = ++dir->sequence;
    node->prepared++;
    cdir_node_adjust_assigned_ver(node, req->version_hash, +1);

    cdir_assign_map_put(dir, a->assignment_id, aidx);
    cdir_pending_add(dir, aidx);
    u32map_put(&dir->room_map, req->room_code_key, aidx);
    for (uint8_t i = 0; i < req->session_count; i++) {
        if ((req->departed_mask >> i) & 1u) continue;
        u32map_put(&dir->session_map, req->session_ids[i], aidx);
    }

    cdir_fill_view(dir, a, out_view);
    return SH_LOBBY_OK;
}

SH_API ShLobbyErr sh_cdir_commit(ShClusterDir *dir, const char *assignment_id, int64_t now_ms,
                                 ShClusterAssignment *out_view) {
    if (!dir || !assignment_id) return SH_LOBBY_ERR_BAD_MSG;
    sh_cdir_sweep(dir, now_ms);
    int32_t aidx = cdir_find_assign(dir, assignment_id);
    if (aidx < 0) return SH_LOBBY_ERR_STALE_ASSIGNMENT;
    CdirAssign *a = &dir->assigns[aidx];
    if (a->state == SH_CDIR_COMMITTED) {
        cdir_fill_view(dir, a, out_view);
        return SH_LOBBY_OK;
    }
    CdirNode *n = (a->node_idx >= 0 && (uint32_t)a->node_idx < dir->node_count)
                ? &dir->nodes[a->node_idx] : NULL;
    if (!n || strcmp(n->generation, a->generation) != 0 ||
        !cdir_usable(dir, n, a->build, a->protocol, now_ms)) {
        cdir_remove_assign(dir, aidx, now_ms);
        return SH_LOBBY_ERR_NODE_UNAVAILABLE;
    }
    if (n->prepared > 0u) n->prepared--;
    n->committed++;
    a->state = SH_CDIR_COMMITTED;
    a->expires_at_ms = 0;
    cdir_pending_remove(dir, aidx);
    cdir_fill_view(dir, a, out_view);
    return SH_LOBBY_OK;
}

SH_API bool sh_cdir_abort(ShClusterDir *dir, const char *assignment_id, int64_t now_ms) {
    if (!dir || !assignment_id) return false;
    int32_t aidx = cdir_find_assign(dir, assignment_id);
    if (aidx < 0 || dir->assigns[aidx].state != SH_CDIR_PREPARED) return false;
    cdir_remove_assign(dir, aidx, now_ms);
    return true;
}

SH_API bool sh_cdir_release(ShClusterDir *dir, const char *assignment_id, int64_t now_ms) {
    if (!dir || !assignment_id) return false;
    int32_t aidx = cdir_find_assign(dir, assignment_id);
    if (aidx < 0) return false;
    cdir_remove_assign(dir, aidx, now_ms);
    return true;
}

SH_API ShLobbyErr sh_cdir_attach_spectator(ShClusterDir *dir, const char *assignment_id, uint32_t session_id) {
    if (!dir || !assignment_id || session_id == 0u) return SH_LOBBY_ERR_BAD_MSG;
    int32_t aidx = cdir_find_assign(dir, assignment_id);
    if (aidx < 0) return SH_LOBBY_ERR_STALE_ASSIGNMENT;
    CdirAssign *a = &dir->assigns[aidx];
    if (a->state != SH_CDIR_COMMITTED || !cdir_owner_available(dir, a)) return SH_LOBBY_ERR_STALE_ASSIGNMENT;

    int32_t cur = u32map_get(&dir->session_map, session_id);
    if (cur >= 0 && cur != aidx) return SH_LOBBY_ERR_SESSION_BUSY;
    for (uint8_t i = 0; i < a->session_count; i++) {
        if (a->session_ids[i] == session_id) return SH_LOBBY_ERR_ROLE_CONFLICT;
    }
    for (uint32_t i = 0; i < a->spectator_count; i++) {
        if (a->spectators[i] == session_id) return SH_LOBBY_OK;
    }
    if (a->spectator_count >= a->spectator_cap) {
        uint32_t nc = a->spectator_cap ? (a->spectator_cap << 1) : 8u;
        uint32_t *ns = (uint32_t *)realloc(a->spectators, (size_t)nc * sizeof(uint32_t));
        if (!ns) return SH_LOBBY_ERR_OOM;
        a->spectators = ns;
        a->spectator_cap = nc;
    }
    a->spectators[a->spectator_count++] = session_id;
    u32map_put(&dir->session_map, session_id, aidx);
    return SH_LOBBY_OK;
}

SH_API bool sh_cdir_detach_spectator(ShClusterDir *dir, const char *assignment_id, uint32_t session_id) {
    if (!dir || !assignment_id || session_id == 0u) return false;
    int32_t aidx = cdir_find_assign(dir, assignment_id);
    if (aidx < 0) return false;
    CdirAssign *a = &dir->assigns[aidx];
    for (uint32_t i = 0; i < a->spectator_count; i++) {
        if (a->spectators[i] == session_id) {
            a->spectators[i] = a->spectators[a->spectator_count - 1u];
            a->spectator_count--;
            if (u32map_get(&dir->session_map, session_id) == aidx) {
                u32map_del(&dir->session_map, session_id);
            }
            return true;
        }
    }
    return false;
}

SH_API ShLobbyErr sh_cdir_attach_player(ShClusterDir *dir, const char *assignment_id, uint32_t session_id) {
    if (!dir || !assignment_id || session_id == 0u) return SH_LOBBY_ERR_BAD_MSG;
    int32_t aidx = cdir_find_assign(dir, assignment_id);
    if (aidx < 0) return SH_LOBBY_ERR_STALE_ASSIGNMENT;
    CdirAssign *a = &dir->assigns[aidx];
    if (a->state != SH_CDIR_COMMITTED) return SH_LOBBY_ERR_STALE_ASSIGNMENT;
    int32_t cur = u32map_get(&dir->session_map, session_id);
    if (cur >= 0 && cur != aidx) return SH_LOBBY_ERR_SESSION_BUSY;
    bool present = false;
    for (uint8_t i = 0; i < a->session_count; i++) {
        if (a->session_ids[i] == session_id) { present = true; break; }
    }
    if (!present) {
        if (a->session_count >= SH_LOBBY_MAX_SEATS) return SH_LOBBY_ERR_ROOM_FULL;
        a->session_ids[a->session_count++] = session_id;
    }
    u32map_put(&dir->session_map, session_id, aidx);
    return SH_LOBBY_OK;
}

SH_API bool sh_cdir_detach_player(ShClusterDir *dir, const char *assignment_id, uint32_t session_id) {
    if (!dir || !assignment_id || session_id == 0u) return false;
    int32_t aidx = cdir_find_assign(dir, assignment_id);
    if (aidx < 0) return false;
    CdirAssign *a = &dir->assigns[aidx];
    if (a->state != SH_CDIR_COMMITTED) return false;
    if (u32map_get(&dir->session_map, session_id) != aidx) return false;
    bool in_roster = false;
    for (uint8_t i = 0; i < a->session_count; i++) {
        if (a->session_ids[i] == session_id) { in_roster = true; break; }
    }
    if (!in_roster) return false;
    u32map_del(&dir->session_map, session_id);
    return true;
}

SH_API bool sh_cdir_by_room(const ShClusterDir *dir, uint32_t room_code_key, ShClusterAssignment *out_view) {
    if (!dir || room_code_key == 0u) return false;
    int32_t aidx = u32map_get(&dir->room_map, room_code_key);
    if (aidx < 0 || !dir->assigns[aidx].active || dir->assigns[aidx].state != SH_CDIR_COMMITTED) {
        return false;
    }
    cdir_fill_view(dir, &dir->assigns[aidx], out_view);
    return true;
}

SH_API bool sh_cdir_by_session(const ShClusterDir *dir, uint32_t session_id, ShClusterAssignment *out_view) {
    if (!dir || session_id == 0u) return false;
    int32_t aidx = u32map_get(&dir->session_map, session_id);
    if (aidx < 0 || !dir->assigns[aidx].active || dir->assigns[aidx].state != SH_CDIR_COMMITTED) {
        return false;
    }
    cdir_fill_view(dir, &dir->assigns[aidx], out_view);
    return true;
}

SH_API uint32_t sh_cdir_sweep(ShClusterDir *dir, int64_t now_ms) {
    if (!dir) return 0u;
    uint32_t swept = 0u;
    if (dir->pending_cnt > 0u && now_ms >= dir->min_pending_exp_ms) {
        int64_t next_min = INT64_MAX;
        uint32_t i = 0u;
        while (i < dir->pending_cnt) {
            int32_t aidx = dir->pending_list[i];
            CdirAssign *a = &dir->assigns[aidx];
            if (a->active && a->state == SH_CDIR_PREPARED && a->expires_at_ms <= now_ms) {
                cdir_remove_assign(dir, aidx, now_ms);
                swept++;
            } else {
                if (a->expires_at_ms < next_min) next_min = a->expires_at_ms;
                i++;
            }
        }
        dir->min_pending_exp_ms = next_min;
    }
    if (dir->tomb_active_cnt > 0u && now_ms >= dir->min_tomb_until_ms) {
        int64_t next_min = INT64_MAX;
        uint32_t i = 0u;
        while (i < dir->tomb_active_cnt) {
            int32_t tidx = dir->tomb_active[i];
            CdirTombstone *t = &dir->tombs[tidx];
            if (t->active && t->until_ms <= now_ms) {
                cdir_tomb_del_slot(dir, tidx);
                swept++;
            } else {
                if (t->until_ms < next_min) next_min = t->until_ms;
                i++;
            }
        }
        dir->min_tomb_until_ms = next_min;
    }
    return swept;
}

SH_API uint32_t sh_cdir_node_load(const ShClusterDir *dir, const char *node_id) {
    if (!dir || !node_id) return 0u;
    int32_t idx = cdir_find_node(dir, node_id);
    if (idx < 0) return 0u;
    return cdir_calc_load(&dir->nodes[idx]);
}
