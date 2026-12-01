/* src/core/data_loader.c — Zero-dependency pure-C23 GameData Loader & Arena JSON Parser
 * Loads Stronghold Protocol JSON data files into ONE immutable lock-free read-only ShDataStore
 * with prewarmed SPFA flow fields for all stages and direct Wave/Chess battle builders. */

#include "stronghold/sh_data.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Pure-C23 String & Hash Helpers
 * ========================================================================= */

static inline uint32_t fnv1a_bytes(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint8_t)s[i];
        h *= 16777619u;
    }
    return h;
}

static inline uint32_t fnv1a_str(const char *s) {
    uint32_t h = 2166136261u;
    if (!s) return h;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint32_t)(*p);
        h *= 16777619u;
    }
    return h;
}

static void copy_str(char *dst, size_t dst_sz, const char *src, size_t src_len) {
    if (!dst || dst_sz == 0) return;
    if (!src || src_len == 0) {
        dst[0] = '\0';
        return;
    }
    size_t n = src_len < (dst_sz - 1) ? src_len : (dst_sz - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void copy_cstr(char *dst, size_t dst_sz, const char *src) {
    if (!src) {
        if (dst && dst_sz > 0) dst[0] = '\0';
        return;
    }
    copy_str(dst, dst_sz, src, strlen(src));
}

static inline int ascii_tolower(int c) {
    return (c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c;
}

static bool str_ieq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (ascii_tolower((unsigned char)*a) != ascii_tolower((unsigned char)*b)) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool str_starts_ci(const char *s, const char *prefix) {
    if (!s || !prefix) return false;
    while (*prefix) {
        if (!*s || ascii_tolower((unsigned char)*s) != ascii_tolower((unsigned char)*prefix)) return false;
        s++;
        prefix++;
    }
    return true;
}

static bool str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && ascii_tolower((unsigned char)p[i]) == ascii_tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

/* =========================================================================
 * Zero-Dependency RFC 8259 Arena JSON Parser
 * ========================================================================= */

typedef enum ShJsonType {
    SHJ_NULL = 0,
    SHJ_BOOL = 1,
    SHJ_NUM  = 2,
    SHJ_STR  = 3,
    SHJ_ARR  = 4,
    SHJ_OBJ  = 5
} ShJsonType;

typedef struct ShJsonVal {
    uint8_t type;
    uint8_t bval;
    uint16_t _pad;
    uint32_t len;     /* string byte length, array count, or object pair count */
    union {
        double num;
        uint32_t off; /* offset into str_buf, arr_elems, or obj_pairs */
    } u;
} ShJsonVal;

typedef struct ShJsonPair {
    uint32_t key_off;
    uint32_t key_len;
    uint32_t key_hash;
    uint32_t val_idx;
} ShJsonPair;

typedef struct ShJsonArena {
    ShJsonVal *vals;
    uint32_t val_count;
    uint32_t val_cap;

    uint32_t *arr_elems;
    uint32_t arr_count;
    uint32_t arr_cap;

    ShJsonPair *obj_pairs;
    uint32_t pair_count;
    uint32_t pair_cap;

    char *str_buf;
    uint32_t str_len;
    uint32_t str_cap;
} ShJsonArena;

typedef struct ShJsonParser {
    const char *src;
    size_t len;
    size_t pos;
    int32_t depth;
    bool err;
    ShJsonArena *a;

    /* Reusable scratch stacks for contiguous array/object collection */
    uint32_t *tmp_elems;
    uint32_t tmp_elem_len;
    uint32_t tmp_elem_cap;

    ShJsonPair *tmp_pairs;
    uint32_t tmp_pair_len;
    uint32_t tmp_pair_cap;
} ShJsonParser;

#define SH_JSON_MAX_DEPTH 128

static void json_arena_init(ShJsonArena *a, size_t hint_bytes) {
    memset(a, 0, sizeof(*a));
    uint32_t vcap = (uint32_t)(hint_bytes / 16 + 64);
    uint32_t scap = (uint32_t)(hint_bytes / 2 + 256);
    uint32_t pcap = (uint32_t)(hint_bytes / 32 + 64);
    uint32_t acap = (uint32_t)(hint_bytes / 32 + 64);

    a->vals = (ShJsonVal *)malloc((size_t)vcap * sizeof(ShJsonVal));
    a->val_cap = a->vals ? vcap : 0;

    a->str_buf = (char *)malloc((size_t)scap);
    a->str_cap = a->str_buf ? scap : 0;

    a->obj_pairs = (ShJsonPair *)malloc((size_t)pcap * sizeof(ShJsonPair));
    a->pair_cap = a->obj_pairs ? pcap : 0;

    a->arr_elems = (uint32_t *)malloc((size_t)acap * sizeof(uint32_t));
    a->arr_cap = a->arr_elems ? acap : 0;
}

static void json_arena_free(ShJsonArena *a) {
    if (!a) return;
    free(a->vals);
    free(a->arr_elems);
    free(a->obj_pairs);
    free(a->str_buf);
    memset(a, 0, sizeof(*a));
}

static bool arena_ensure_vals(ShJsonArena *a, uint32_t need) {
    if (need <= a->val_cap) return true;
    uint32_t ncap = a->val_cap ? a->val_cap * 2u : 64u;
    while (ncap < need) ncap *= 2u;
    ShJsonVal *nv = (ShJsonVal *)realloc(a->vals, (size_t)ncap * sizeof(ShJsonVal));
    if (!nv) return false;
    a->vals = nv;
    a->val_cap = ncap;
    return true;
}

static bool arena_ensure_str(ShJsonArena *a, uint32_t need) {
    if (need <= a->str_cap) return true;
    uint32_t ncap = a->str_cap ? a->str_cap * 2u : 256u;
    while (ncap < need) ncap *= 2u;
    char *ns = (char *)realloc(a->str_buf, (size_t)ncap);
    if (!ns) return false;
    a->str_buf = ns;
    a->str_cap = ncap;
    return true;
}

static bool arena_ensure_arr(ShJsonArena *a, uint32_t need) {
    if (need <= a->arr_cap) return true;
    uint32_t ncap = a->arr_cap ? a->arr_cap * 2u : 64u;
    while (ncap < need) ncap *= 2u;
    uint32_t *na = (uint32_t *)realloc(a->arr_elems, (size_t)ncap * sizeof(uint32_t));
    if (!na) return false;
    a->arr_elems = na;
    a->arr_cap = ncap;
    return true;
}

static bool arena_ensure_pairs(ShJsonArena *a, uint32_t need) {
    if (need <= a->pair_cap) return true;
    uint32_t ncap = a->pair_cap ? a->pair_cap * 2u : 64u;
    while (ncap < need) ncap *= 2u;
    ShJsonPair *np = (ShJsonPair *)realloc(a->obj_pairs, (size_t)ncap * sizeof(ShJsonPair));
    if (!np) return false;
    a->obj_pairs = np;
    a->pair_cap = ncap;
    return true;
}

static uint32_t arena_alloc_val(ShJsonArena *a, ShJsonType type) {
    if (!arena_ensure_vals(a, a->val_count + 1u)) return UINT32_MAX;
    uint32_t idx = a->val_count++;
    memset(&a->vals[idx], 0, sizeof(ShJsonVal));
    a->vals[idx].type = (uint8_t)type;
    return idx;
}

static bool parser_push_tmp_elem(ShJsonParser *p, uint32_t idx) {
    if (p->tmp_elem_len >= p->tmp_elem_cap) {
        uint32_t ncap = p->tmp_elem_cap ? p->tmp_elem_cap * 2u : 64u;
        uint32_t *ne = (uint32_t *)realloc(p->tmp_elems, (size_t)ncap * sizeof(uint32_t));
        if (!ne) return false;
        p->tmp_elems = ne;
        p->tmp_elem_cap = ncap;
    }
    p->tmp_elems[p->tmp_elem_len++] = idx;
    return true;
}

static bool parser_push_tmp_pair(ShJsonParser *p, ShJsonPair pair) {
    if (p->tmp_pair_len >= p->tmp_pair_cap) {
        uint32_t ncap = p->tmp_pair_cap ? p->tmp_pair_cap * 2u : 64u;
        ShJsonPair *np = (ShJsonPair *)realloc(p->tmp_pairs, (size_t)ncap * sizeof(ShJsonPair));
        if (!np) return false;
        p->tmp_pairs = np;
        p->tmp_pair_cap = ncap;
    }
    p->tmp_pairs[p->tmp_pair_len++] = pair;
    return true;
}

static inline void skip_ws(ShJsonParser *p) {
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p->pos++;
        else break;
    }
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_hex4(ShJsonParser *p, uint32_t *out) {
    if (p->pos + 4 > p->len) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int d = hex_val(p->src[p->pos + (size_t)i]);
        if (d < 0) return false;
        v = (v << 4) | (uint32_t)d;
    }
    p->pos += 4;
    *out = v;
    return true;
}

static bool arena_append_utf8(ShJsonArena *a, uint32_t cp) {
    if (!arena_ensure_str(a, a->str_len + 5u)) return false;
    if (cp <= 0x7Fu) {
        a->str_buf[a->str_len++] = (char)cp;
    } else if (cp <= 0x7FFu) {
        a->str_buf[a->str_len++] = (char)(0xC0u | (cp >> 6));
        a->str_buf[a->str_len++] = (char)(0x80u | (cp & 0x3Fu));
    } else if (cp <= 0xFFFFu) {
        a->str_buf[a->str_len++] = (char)(0xE0u | (cp >> 12));
        a->str_buf[a->str_len++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        a->str_buf[a->str_len++] = (char)(0x80u | (cp & 0x3Fu));
    } else if (cp <= 0x10FFFFu) {
        a->str_buf[a->str_len++] = (char)(0xF0u | (cp >> 18));
        a->str_buf[a->str_len++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        a->str_buf[a->str_len++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        a->str_buf[a->str_len++] = (char)(0x80u | (cp & 0x3Fu));
    } else {
        a->str_buf[a->str_len++] = '?';
    }
    return true;
}

static bool parse_string_raw(ShJsonParser *p, uint32_t *out_off, uint32_t *out_len) {
    if (p->pos >= p->len || p->src[p->pos] != '"') {
        p->err = true;
        return false;
    }
    p->pos++; /* skip opening '"' */
    uint32_t start_off = p->a->str_len;

    /* Fast path: scan ahead for unescaped string */
    size_t scan = p->pos;
    bool has_escape = false;
    while (scan < p->len) {
        unsigned char c = (unsigned char)p->src[scan];
        if (c == '"') break;
        if (c == '\\') { has_escape = true; break; }
        if (c < 0x20u) { p->err = true; return false; }
        scan++;
    }
    if (!has_escape) {
        if (scan >= p->len || p->src[scan] != '"') {
            p->err = true;
            return false;
        }
        uint32_t slen = (uint32_t)(scan - p->pos);
        if (!arena_ensure_str(p->a, start_off + slen + 1u)) {
            p->err = true;
            return false;
        }
        if (slen > 0) memcpy(p->a->str_buf + start_off, p->src + p->pos, slen);
        p->a->str_buf[start_off + slen] = '\0';
        p->a->str_len = start_off + slen + 1u;
        p->pos = scan + 1;
        *out_off = start_off;
        *out_len = slen;
        return true;
    }

    /* Escaped string path */
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->src[p->pos++];
        if (c == '"') {
            if (!arena_ensure_str(p->a, p->a->str_len + 1u)) {
                p->err = true;
                return false;
            }
            uint32_t slen = p->a->str_len - start_off;
            p->a->str_buf[p->a->str_len++] = '\0';
            *out_off = start_off;
            *out_len = slen;
            return true;
        }
        if (c < 0x20u) {
            p->err = true;
            return false;
        }
        if (c != '\\') {
            if (!arena_ensure_str(p->a, p->a->str_len + 1u)) { p->err = true; return false; }
            p->a->str_buf[p->a->str_len++] = (char)c;
            continue;
        }
        if (p->pos >= p->len) { p->err = true; return false; }
        char esc = p->src[p->pos++];
        char out_ch = 0;
        switch (esc) {
            case '"':  out_ch = '"';  break;
            case '\\': out_ch = '\\'; break;
            case '/':  out_ch = '/';  break;
            case 'b':  out_ch = '\b'; break;
            case 'f':  out_ch = '\f'; break;
            case 'n':  out_ch = '\n'; break;
            case 'r':  out_ch = '\r'; break;
            case 't':  out_ch = '\t'; break;
            case 'u': {
                uint32_t cp = 0;
                if (!parse_hex4(p, &cp)) { p->err = true; return false; }
                /* UTF-16 surrogate pair */
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    if (p->pos + 2 <= p->len && p->src[p->pos] == '\\' && p->src[p->pos + 1] == 'u') {
                        p->pos += 2;
                        uint32_t low = 0;
                        if (!parse_hex4(p, &low)) { p->err = true; return false; }
                        if (low >= 0xDC00u && low <= 0xDFFFu) {
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                        }
                    }
                }
                if (!arena_append_utf8(p->a, cp)) { p->err = true; return false; }
                continue;
            }
            default:
                p->err = true;
                return false;
        }
        if (!arena_ensure_str(p->a, p->a->str_len + 1u)) { p->err = true; return false; }
        p->a->str_buf[p->a->str_len++] = out_ch;
    }
    p->err = true;
    return false;
}

static uint32_t parse_value(ShJsonParser *p);

static uint32_t parse_array(ShJsonParser *p) {
    p->pos++; /* skip '[' */
    uint32_t vidx = arena_alloc_val(p->a, SHJ_ARR);
    if (vidx == UINT32_MAX) { p->err = true; return UINT32_MAX; }

    skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == ']') {
        p->pos++;
        return vidx;
    }

    uint32_t base = p->tmp_elem_len;
    for (;;) {
        skip_ws(p);
        uint32_t elem = parse_value(p);
        if (p->err || elem == UINT32_MAX) { p->tmp_elem_len = base; return UINT32_MAX; }
        if (!parser_push_tmp_elem(p, elem)) { p->err = true; p->tmp_elem_len = base; return UINT32_MAX; }
        skip_ws(p);
        if (p->pos >= p->len) { p->err = true; p->tmp_elem_len = base; return UINT32_MAX; }
        if (p->src[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->src[p->pos] == ']') {
            p->pos++;
            break;
        }
        p->err = true;
        p->tmp_elem_len = base;
        return UINT32_MAX;
    }

    uint32_t cnt = p->tmp_elem_len - base;
    if (!arena_ensure_arr(p->a, p->a->arr_count + cnt)) {
        p->err = true;
        p->tmp_elem_len = base;
        return UINT32_MAX;
    }
    uint32_t off = p->a->arr_count;
    memcpy(p->a->arr_elems + off, p->tmp_elems + base, (size_t)cnt * sizeof(uint32_t));
    p->a->arr_count += cnt;
    p->tmp_elem_len = base;

    p->a->vals[vidx].len = cnt;
    p->a->vals[vidx].u.off = off;
    return vidx;
}

static uint32_t parse_object(ShJsonParser *p) {
    p->pos++; /* skip '{' */
    uint32_t vidx = arena_alloc_val(p->a, SHJ_OBJ);
    if (vidx == UINT32_MAX) { p->err = true; return UINT32_MAX; }

    skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == '}') {
        p->pos++;
        return vidx;
    }

    uint32_t base = p->tmp_pair_len;
    for (;;) {
        skip_ws(p);
        uint32_t koff = 0, klen = 0;
        if (!parse_string_raw(p, &koff, &klen)) { p->tmp_pair_len = base; return UINT32_MAX; }
        skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != ':') {
            p->err = true;
            p->tmp_pair_len = base;
            return UINT32_MAX;
        }
        p->pos++;
        skip_ws(p);
        uint32_t cval = parse_value(p);
        if (p->err || cval == UINT32_MAX) { p->tmp_pair_len = base; return UINT32_MAX; }

        ShJsonPair pair;
        pair.key_off = koff;
        pair.key_len = klen;
        pair.key_hash = fnv1a_bytes(p->a->str_buf + koff, klen);
        pair.val_idx = cval;
        if (!parser_push_tmp_pair(p, pair)) { p->err = true; p->tmp_pair_len = base; return UINT32_MAX; }

        skip_ws(p);
        if (p->pos >= p->len) { p->err = true; p->tmp_pair_len = base; return UINT32_MAX; }
        if (p->src[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->src[p->pos] == '}') {
            p->pos++;
            break;
        }
        p->err = true;
        p->tmp_pair_len = base;
        return UINT32_MAX;
    }

    uint32_t cnt = p->tmp_pair_len - base;
    if (!arena_ensure_pairs(p->a, p->a->pair_count + cnt)) {
        p->err = true;
        p->tmp_pair_len = base;
        return UINT32_MAX;
    }
    uint32_t off = p->a->pair_count;
    memcpy(p->a->obj_pairs + off, p->tmp_pairs + base, (size_t)cnt * sizeof(ShJsonPair));
    p->a->pair_count += cnt;
    p->tmp_pair_len = base;

    p->a->vals[vidx].len = cnt;
    p->a->vals[vidx].u.off = off;
    return vidx;
}

static uint32_t parse_number(ShJsonParser *p) {
    size_t start = p->pos;
    if (p->pos < p->len && p->src[p->pos] == '-') p->pos++;
    if (p->pos >= p->len) { p->err = true; return UINT32_MAX; }

    if (p->src[p->pos] == '0') {
        p->pos++;
    } else if (p->src[p->pos] >= '1' && p->src[p->pos] <= '9') {
        while (p->pos < p->len && p->src[p->pos] >= '0' && p->src[p->pos] <= '9') p->pos++;
    } else {
        p->err = true;
        return UINT32_MAX;
    }

    bool is_float = false;
    if (p->pos < p->len && p->src[p->pos] == '.') {
        is_float = true;
        p->pos++;
        if (p->pos >= p->len || p->src[p->pos] < '0' || p->src[p->pos] > '9') {
            p->err = true;
            return UINT32_MAX;
        }
        while (p->pos < p->len && p->src[p->pos] >= '0' && p->src[p->pos] <= '9') p->pos++;
    }
    if (p->pos < p->len && (p->src[p->pos] == 'e' || p->src[p->pos] == 'E')) {
        is_float = true;
        p->pos++;
        if (p->pos < p->len && (p->src[p->pos] == '+' || p->src[p->pos] == '-')) p->pos++;
        if (p->pos >= p->len || p->src[p->pos] < '0' || p->src[p->pos] > '9') {
            p->err = true;
            return UINT32_MAX;
        }
        while (p->pos < p->len && p->src[p->pos] >= '0' && p->src[p->pos] <= '9') p->pos++;
    }

    double num = 0.0;
    size_t nlen = p->pos - start;
    if (!is_float && nlen <= 15) {
        bool neg = (p->src[start] == '-');
        size_t i = neg ? start + 1 : start;
        int64_t iv = 0;
        while (i < p->pos) {
            iv = iv * 10 + (p->src[i] - '0');
            i++;
        }
        num = neg ? -(double)iv : (double)iv;
    } else {
        char buf[64];
        const char *num_ptr = p->src + start;
        char *endp = NULL;
        if (nlen < sizeof(buf)) {
            memcpy(buf, num_ptr, nlen);
            buf[nlen] = '\0';
            num = strtod(buf, &endp);
        } else {
            char *heap_buf = (char *)malloc(nlen + 1);
            if (!heap_buf) { p->err = true; return UINT32_MAX; }
            memcpy(heap_buf, num_ptr, nlen);
            heap_buf[nlen] = '\0';
            num = strtod(heap_buf, &endp);
            free(heap_buf);
        }
    }

    uint32_t vidx = arena_alloc_val(p->a, SHJ_NUM);
    if (vidx == UINT32_MAX) { p->err = true; return UINT32_MAX; }
    p->a->vals[vidx].u.num = num;
    return vidx;
}

static uint32_t parse_value(ShJsonParser *p) {
    skip_ws(p);
    if (p->pos >= p->len) { p->err = true; return UINT32_MAX; }
    if (p->depth >= SH_JSON_MAX_DEPTH) { p->err = true; return UINT32_MAX; }

    char c = p->src[p->pos];
    if (c == '{') {
        p->depth++;
        uint32_t r = parse_object(p);
        p->depth--;
        return r;
    }
    if (c == '[') {
        p->depth++;
        uint32_t r = parse_array(p);
        p->depth--;
        return r;
    }
    if (c == '"') {
        uint32_t off = 0, slen = 0;
        if (!parse_string_raw(p, &off, &slen)) return UINT32_MAX;
        uint32_t vidx = arena_alloc_val(p->a, SHJ_STR);
        if (vidx == UINT32_MAX) { p->err = true; return UINT32_MAX; }
        p->a->vals[vidx].len = slen;
        p->a->vals[vidx].u.off = off;
        return vidx;
    }
    if (c == 't') {
        if (p->pos + 4 <= p->len && memcmp(p->src + p->pos, "true", 4) == 0) {
            p->pos += 4;
            uint32_t vidx = arena_alloc_val(p->a, SHJ_BOOL);
            if (vidx == UINT32_MAX) { p->err = true; return UINT32_MAX; }
            p->a->vals[vidx].bval = 1;
            return vidx;
        }
        p->err = true;
        return UINT32_MAX;
    }
    if (c == 'f') {
        if (p->pos + 5 <= p->len && memcmp(p->src + p->pos, "false", 5) == 0) {
            p->pos += 5;
            uint32_t vidx = arena_alloc_val(p->a, SHJ_BOOL);
            if (vidx == UINT32_MAX) { p->err = true; return UINT32_MAX; }
            p->a->vals[vidx].bval = 0;
            return vidx;
        }
        p->err = true;
        return UINT32_MAX;
    }
    if (c == 'n') {
        if (p->pos + 4 <= p->len && memcmp(p->src + p->pos, "null", 4) == 0) {
            p->pos += 4;
            return arena_alloc_val(p->a, SHJ_NULL);
        }
        p->err = true;
        return UINT32_MAX;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        return parse_number(p);
    }

    p->err = true;
    return UINT32_MAX;
}

static bool json_parse(const char *src, size_t len, ShJsonArena *arena, uint32_t *out_root) {
    json_arena_init(arena, len);
    if (!arena->vals || !arena->str_buf || !arena->obj_pairs || !arena->arr_elems) {
        json_arena_free(arena);
        return false;
    }

    /* Skip optional UTF-8 BOM */
    size_t start = 0;
    if (len >= 3 && (unsigned char)src[0] == 0xEFu && (unsigned char)src[1] == 0xBBu && (unsigned char)src[2] == 0xBFu) {
        start = 3;
    }

    ShJsonParser p;
    memset(&p, 0, sizeof(p));
    p.src = src;
    p.len = len;
    p.pos = start;
    p.a = arena;

    uint32_t root = parse_value(&p);
    if (!p.err && root != UINT32_MAX) {
        skip_ws(&p);
        if (p.pos != p.len) p.err = true;
    }

    free(p.tmp_elems);
    free(p.tmp_pairs);

    if (p.err || root == UINT32_MAX) {
        json_arena_free(arena);
        return false;
    }
    *out_root = root;
    return true;
}

/* JSON query helpers */
static inline const ShJsonVal *jval(const ShJsonArena *a, uint32_t idx) {
    return (idx < a->val_count) ? &a->vals[idx] : NULL;
}

static uint32_t jobj_get(const ShJsonArena *a, uint32_t obj_idx, const char *key) {
    const ShJsonVal *v = jval(a, obj_idx);
    if (!v || v->type != SHJ_OBJ || !key) return UINT32_MAX;
    uint32_t klen = (uint32_t)strlen(key);
    uint32_t khash = fnv1a_bytes(key, klen);
    const ShJsonPair *pairs = a->obj_pairs + v->u.off;
    for (uint32_t i = 0; i < v->len; i++) {
        if (pairs[i].key_hash == khash && pairs[i].key_len == klen &&
            memcmp(a->str_buf + pairs[i].key_off, key, klen) == 0) {
            return pairs[i].val_idx;
        }
    }
    return UINT32_MAX;
}

static const char *jstr(const ShJsonArena *a, uint32_t idx, const char *def_val) {
    const ShJsonVal *v = jval(a, idx);
    if (!v || v->type != SHJ_STR) return def_val;
    return a->str_buf + v->u.off;
}

static double jnum(const ShJsonArena *a, uint32_t idx, double def_val) {
    const ShJsonVal *v = jval(a, idx);
    if (!v) return def_val;
    if (v->type == SHJ_NUM) return isfinite(v->u.num) ? v->u.num : def_val;
    if (v->type == SHJ_STR && v->len > 0) {
        const char *s = a->str_buf + v->u.off;
        char *endp = NULL;
        double d = strtod(s, &endp);
        if (endp && endp != s && isfinite(d)) return d;
    }
    return def_val;
}

static int32_t jint(const ShJsonArena *a, uint32_t idx, int32_t def_val) {
    const ShJsonVal *v = jval(a, idx);
    if (!v || (v->type != SHJ_NUM && v->type != SHJ_STR)) return def_val;
    double d = jnum(a, idx, (double)def_val);
    return (int32_t)llround(d);
}

static bool jbool(const ShJsonArena *a, uint32_t idx, bool def_val) {
    const ShJsonVal *v = jval(a, idx);
    if (!v) return def_val;
    if (v->type == SHJ_BOOL) return v->bval != 0;
    if (v->type == SHJ_NUM) return v->u.num != 0.0;
    return def_val;
}

static bool jpair_rc(const ShJsonArena *a, uint32_t idx, int32_t *out_r, int32_t *out_c) {
    const ShJsonVal *v = jval(a, idx);
    if (!v) return false;
    if (v->type == SHJ_ARR && v->len >= 2) {
        *out_r = jint(a, a->arr_elems[v->u.off], 0);
        *out_c = jint(a, a->arr_elems[v->u.off + 1], 0);
        return true;
    }
    if (v->type == SHJ_OBJ) {
        uint32_t r_idx = jobj_get(a, idx, "row");
        if (r_idx == UINT32_MAX) r_idx = jobj_get(a, idx, "r");
        uint32_t c_idx = jobj_get(a, idx, "col");
        if (c_idx == UINT32_MAX) c_idx = jobj_get(a, idx, "c");
        if (r_idx != UINT32_MAX && c_idx != UINT32_MAX) {
            *out_r = jint(a, r_idx, 0);
            *out_c = jint(a, c_idx, 0);
            return true;
        }
    }
    return false;
}

static char *read_file_text(const char *dir, const char *filename, size_t *out_len) {
    if (!dir || !filename) return NULL;
    size_t dlen = strlen(dir);
    size_t flen = strlen(filename);
    bool need_slash = (dlen > 0 && dir[dlen - 1] != '/');
    size_t plen = dlen + (need_slash ? 1 : 0) + flen + 1;
    char *path = (char *)malloc(plen);
    if (!path) return NULL;
    memcpy(path, dir, dlen);
    size_t off = dlen;
    if (need_slash) path[off++] = '/';
    memcpy(path + off, filename, flen);
    path[off + flen] = '\0';

    FILE *fp = fopen(path, "rb");
    free(path);
    if (!fp) return NULL;

    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0) { fclose(fp); return NULL; }
    rewind(fp);

    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return NULL; }
    size_t rd = (sz > 0) ? fread(buf, 1, (size_t)sz, fp) : 0;
    fclose(fp);
    buf[rd] = '\0';
    *out_len = rd;
    return buf;
}

static bool load_json_file(const char *dir, const char *filename, ShJsonArena *arena, uint32_t *out_root) {
    size_t flen = 0;
    char *text = read_file_text(dir, filename, &flen);
    if (!text) return false;
    bool ok = json_parse(text, flen, arena, out_root);
    free(text);
    return ok;
}

/* =========================================================================
 * Open-Addressed FNV-1a Hash Table Helpers
 * ========================================================================= */

static void ht_clear(int16_t *ht, int32_t cap) {
    for (int32_t i = 0; i < cap; i++) ht[i] = -1;
}

static void ht_insert(int16_t *ht, int32_t cap, const char *key, int32_t idx) {
    if (!key || !*key || cap <= 0) return;
    uint32_t mask = (uint32_t)(cap - 1);
    uint32_t slot = fnv1a_str(key) & mask;
    for (int32_t probe = 0; probe < cap; probe++) {
        uint32_t s = (slot + (uint32_t)probe) & mask;
        if (ht[s] < 0) {
            ht[s] = (int16_t)idx;
            return;
        }
    }
}

/* =========================================================================
 * Blackboard Parsing Helpers
 * ========================================================================= */

static void bb_add_entry(ShBbEntry *bb, int32_t *count, const char *key, size_t klen, double val) {
    if (!bb || !count || !key || klen == 0 || !isfinite(val)) return;
    /* Do not overwrite existing key */
    for (int32_t i = 0; i < *count; i++) {
        if (strlen(bb[i].key) == klen && memcmp(bb[i].key, key, klen) == 0) return;
    }
    if (*count >= SH_DATA_MAX_BB) return;
    copy_str(bb[*count].key, sizeof(bb[*count].key), key, klen);
    bb[*count].val = val;
    (*count)++;
}

static void parse_bb_object(const ShJsonArena *a, uint32_t obj_idx, ShBbEntry *bb, int32_t *count) {
    const ShJsonVal *v = jval(a, obj_idx);
    if (!v) return;
    if (v->type == SHJ_OBJ) {
        const ShJsonPair *pairs = a->obj_pairs + v->u.off;
        for (uint32_t i = 0; i < v->len; i++) {
            const ShJsonVal *pv = jval(a, pairs[i].val_idx);
            if (!pv) continue;
            if (pv->type == SHJ_NUM) {
                bb_add_entry(bb, count, a->str_buf + pairs[i].key_off, pairs[i].key_len, pv->u.num);
            } else if (pv->type == SHJ_BOOL) {
                bb_add_entry(bb, count, a->str_buf + pairs[i].key_off, pairs[i].key_len, pv->bval ? 1.0 : 0.0);
            }
        }
    } else if (v->type == SHJ_ARR) {
        for (uint32_t i = 0; i < v->len; i++) {
            uint32_t eidx = a->arr_elems[v->u.off + i];
            const char *k = jstr(a, jobj_get(a, eidx, "key"), NULL);
            if (!k) continue;
            uint32_t vi = jobj_get(a, eidx, "value");
            if (vi != UINT32_MAX) {
                bb_add_entry(bb, count, k, strlen(k), jnum(a, vi, 0.0));
            }
        }
    }
}

/* =========================================================================
 * Domain Enum Parsers (exact match to reference normalisers)
 * ========================================================================= */

static uint8_t parse_dir_str(const char *s) {
    if (!s) return SH_DIR_UP;
    if (str_ieq(s, "UP")) return SH_DIR_UP;
    if (str_ieq(s, "RIGHT")) return SH_DIR_RIGHT;
    if (str_ieq(s, "DOWN")) return SH_DIR_DOWN;
    if (str_ieq(s, "LEFT")) return SH_DIR_LEFT;
    return SH_DIR_RIGHT;
}

static uint8_t parse_dmg_type(const char *s, uint8_t fallback, bool *out_is_none) {
    if (out_is_none) *out_is_none = false;
    if (!s || !*s) return fallback;
    if (str_starts_ci(s, "PHYS")) return SH_DMG_PHYS;
    if (str_starts_ci(s, "MAG") || str_ieq(s, "ARTS")) return SH_DMG_ARTS;
    if (str_ieq(s, "HEAL") || str_ieq(s, "HEALING")) return SH_DMG_HEAL;
    if (str_ieq(s, "TRUE") || str_ieq(s, "REAL") || str_ieq(s, "PURE")) return SH_DMG_TRUE;
    if (str_starts_ci(s, "ELEM")) return SH_DMG_ELEMENTAL;
    if (str_ieq(s, "NONE") || str_ieq(s, "NO_DAMAGE") || str_ieq(s, "NO")) {
        if (out_is_none) *out_is_none = true;
        return fallback;
    }
    return fallback;
}

static uint8_t parse_priority(const char *s) {
    if (!s || !*s) return SH_PRIO_NONE;
    if (str_ieq(s, "fly")) return SH_PRIO_FLY;
    if (str_ieq(s, "lowDef") || str_ieq(s, "lowestDef")) return SH_PRIO_LOW_DEF;
    if (str_ieq(s, "highDef") || str_ieq(s, "highestDef")) return SH_PRIO_HIGH_DEF;
    if (str_ieq(s, "ranged")) return SH_PRIO_RANGED;
    if (str_ieq(s, "lowestHp")) return SH_PRIO_LOWEST_HP;
    if (str_ieq(s, "highestHp")) return SH_PRIO_HIGHEST_HP;
    if (str_ieq(s, "lowestHpRatio")) return SH_PRIO_LOWEST_HP_RATIO;
    if (str_ieq(s, "highestAtk")) return SH_PRIO_HIGHEST_ATK;
    if (str_ieq(s, "boss")) return SH_PRIO_BOSS;
    if (str_ieq(s, "elite")) return SH_PRIO_ELITE;
    if (str_ieq(s, "notBurst")) return SH_PRIO_NOT_BURST;
    if (str_ieq(s, "ground")) return SH_PRIO_GROUND;
    if (str_ieq(s, "heaviest")) return SH_PRIO_HEAVIEST;
    if (str_ieq(s, "nearest")) return SH_PRIO_NEAREST;
    if (str_ieq(s, "farthest")) return SH_PRIO_FARTHEST;
    return SH_PRIO_NONE;
}

static double projectile_speed_for(const char *proj) {
    if (!proj || !*proj) return 0.0;
    if (str_ieq(proj, "none") || str_ieq(proj, "beam")) return 0.0;
    if (str_ieq(proj, "arrow")) return 14.0;
    if (str_ieq(proj, "bolt")) return 11.0;
    if (str_ieq(proj, "bomb") || str_ieq(proj, "lob")) return 8.0;
    if (str_ieq(proj, "orb")) return 10.0;
    if (str_ieq(proj, "drone")) return 16.0;
    if (str_ieq(proj, "boomerang")) return 15.0;
    if (str_ieq(proj, "enemy")) return 10.0;
    if (str_ieq(proj, "droneBomb")) return 5.0;
    return SH_PROJECTILE_SPEED;
}

static uint32_t parse_immunity_name(const char *s) {
    if (!s) return 0u;
    if (str_contains_ci(s, "stun")) return SH_IMMUNE_STUN;
    if (str_contains_ci(s, "frozen") || str_contains_ci(s, "freeze")) return SH_IMMUNE_FROZEN;
    if (str_contains_ci(s, "sleep")) return SH_IMMUNE_SLEEP;
    if (str_contains_ci(s, "silence")) return SH_IMMUNE_SILENCE;
    if (str_contains_ci(s, "fear")) return SH_IMMUNE_FEARED;
    if (str_contains_ci(s, "levitat")) return SH_IMMUNE_LEVITATE;
    if (str_contains_ci(s, "palsy")) return SH_IMMUNE_PALSY;
    if (str_contains_ci(s, "cold")) return SH_IMMUNE_COLD;
    return 0u;
}

static uint32_t parse_immunities(const ShJsonArena *a, uint32_t imm_idx, uint32_t other_idx) {
    uint32_t mask = 0u;
    const ShJsonVal *v = jval(a, imm_idx);
    if (v) {
        if (v->type == SHJ_OBJ) {
            const ShJsonPair *pairs = a->obj_pairs + v->u.off;
            for (uint32_t i = 0; i < v->len; i++) {
                if (jbool(a, pairs[i].val_idx, false)) {
                    mask |= parse_immunity_name(a->str_buf + pairs[i].key_off);
                }
            }
        } else if (v->type == SHJ_ARR) {
            for (uint32_t i = 0; i < v->len; i++) {
                mask |= parse_immunity_name(jstr(a, a->arr_elems[v->u.off + i], NULL));
            }
        }
    }
    const ShJsonVal *ov = jval(a, other_idx);
    if (ov && ov->type == SHJ_ARR) {
        for (uint32_t i = 0; i < ov->len; i++) {
            mask |= parse_immunity_name(jstr(a, a->arr_elems[ov->u.off + i], NULL));
        }
    }
    return mask;
}

static int32_t parse_range_grid(const ShJsonArena *a, uint32_t rg_idx, int32_t *out_rc, int32_t max_cells) {
    const ShJsonVal *v = jval(a, rg_idx);
    if (!v || v->type != SHJ_ARR) return 0;
    int32_t n = 0;
    for (uint32_t i = 0; i < v->len && n < max_cells; i++) {
        int32_t r = 0, c = 0;
        if (jpair_rc(a, a->arr_elems[v->u.off + i], &r, &c)) {
            out_rc[n * 2] = r;
            out_rc[n * 2 + 1] = c;
            n++;
        }
    }
    return n;
}

/* =========================================================================
 * Tile Legend Normalisation (exact match to sim/grid.js normalizeLegendEntry)
 * ========================================================================= */

static uint8_t norm_tile_terrain(const char *s) {
    if (!s || !*s) return SH_TERRAIN_NONE;
    if (str_ieq(s, "mire") || str_ieq(s, "tile_mire")) return SH_TERRAIN_MIRE;
    if (str_ieq(s, "smog") || str_ieq(s, "tile_smog")) return SH_TERRAIN_SMOG;
    if (str_ieq(s, "deepsea") || str_ieq(s, "tile_deepsea") || str_ieq(s, "tile_deepwater")) return SH_TERRAIN_DEEPSEA;
    if (str_ieq(s, "infection") || str_ieq(s, "tile_infection")) return SH_TERRAIN_INFECTION;
    if (str_ieq(s, "speedup") || str_ieq(s, "tile_speedup")) return SH_TERRAIN_SPEEDUP;
    if (str_ieq(s, "duelGrass") || str_ieq(s, "tile_duel_grassland")) return SH_TERRAIN_DUEL_GRASS;
    return SH_TERRAIN_NONE;
}

static uint8_t norm_tile_special(const char *s) {
    if (!s || !*s) return SH_SPECIAL_NONE;
    if (str_ieq(s, "start") || str_ieq(s, "tile_start")) return SH_SPECIAL_START;
    if (str_ieq(s, "end") || str_ieq(s, "tile_end")) return SH_SPECIAL_END;
    if (str_ieq(s, "telin") || str_ieq(s, "tile_telin")) return SH_SPECIAL_TELIN;
    if (str_ieq(s, "telout") || str_ieq(s, "tile_telout")) return SH_SPECIAL_TELOUT;
    return SH_SPECIAL_NONE;
}

static uint8_t norm_tile_pass(const ShJsonArena *a, uint32_t pass_idx, uint32_t gp_idx, uint32_t fp_idx, uint8_t fallback) {
    const ShJsonVal *pv = jval(a, pass_idx);
    if (pv && pv->type != SHJ_NULL) {
        if (pv->type == SHJ_BOOL) return pv->bval ? SH_PASS_ALL : SH_PASS_NONE;
        if (pv->type == SHJ_STR) {
            const char *s = a->str_buf + pv->u.off;
            if (str_ieq(s, "ALL") || str_ieq(s, "GROUND") || str_ieq(s, "WALK")) return SH_PASS_ALL;
            if (str_contains_ci(s, "FLY")) return SH_PASS_FLY;
            if (str_ieq(s, "NONE") || !*s) return SH_PASS_NONE;
            return SH_PASS_ALL;
        }
    }
    const ShJsonVal *gv = jval(a, gp_idx);
    if (gv && gv->type != SHJ_NULL) {
        if (jbool(a, gp_idx, false)) return SH_PASS_ALL;
        return jbool(a, fp_idx, true) ? SH_PASS_FLY : SH_PASS_NONE;
    }
    return fallback;
}

static ShTile apply_legend_entry(ShTile base, const ShJsonArena *a, uint32_t entry_idx) {
    const ShJsonVal *ev = jval(a, entry_idx);
    if (!ev || ev->type != SHJ_OBJ) return base;

    ShTile t = base;
    const char *tkey = jstr(a, jobj_get(a, entry_idx, "tileKey"), NULL);
    if (!tkey) tkey = jstr(a, jobj_get(a, entry_idx, "key"), NULL);

    uint32_t h_idx = jobj_get(a, entry_idx, "height");
    if (h_idx == UINT32_MAX) h_idx = jobj_get(a, entry_idx, "heightType");
    const char *hs = jstr(a, h_idx, NULL);
    if (hs) t.height = str_contains_ci(hs, "HIGH") ? SH_HEIGHT_HIGH : SH_HEIGHT_LOW;

    if (tkey && str_ieq(tkey, "tile_deepsea")) {
        t.build = SH_BUILD_NONE;
    } else {
        uint32_t b_idx = jobj_get(a, entry_idx, "build");
        if (b_idx == UINT32_MAX) b_idx = jobj_get(a, entry_idx, "buildable");
        if (b_idx == UINT32_MAX) b_idx = jobj_get(a, entry_idx, "buildableType");
        const ShJsonVal *bv = jval(a, b_idx);
        if (bv && bv->type != SHJ_NULL) {
            if (bv->type == SHJ_BOOL) {
                t.build = bv->bval ? SH_BUILD_ALL : SH_BUILD_NONE;
            } else if (bv->type == SHJ_STR) {
                const char *bs = a->str_buf + bv->u.off;
                if (str_ieq(bs, "ALL")) t.build = SH_BUILD_ALL;
                else if (str_ieq(bs, "MELEE")) t.build = SH_BUILD_MELEE;
                else if (str_ieq(bs, "RANGED")) t.build = SH_BUILD_RANGED;
                else t.build = SH_BUILD_NONE;
            }
        }
    }

    uint32_t p_idx = jobj_get(a, entry_idx, "pass");
    if (p_idx == UINT32_MAX) p_idx = jobj_get(a, entry_idx, "passable");
    if (p_idx == UINT32_MAX) p_idx = jobj_get(a, entry_idx, "passableMask");
    t.pass = norm_tile_pass(a, p_idx, jobj_get(a, entry_idx, "groundPassable"),
                            jobj_get(a, entry_idx, "flyPassable"), t.pass);

    const char *terr_s = jstr(a, jobj_get(a, entry_idx, "terrain"), NULL);
    const char *spec_s = jstr(a, jobj_get(a, entry_idx, "special"), NULL);

    uint8_t terr = norm_tile_terrain(terr_s);
    if (terr == SH_TERRAIN_NONE && spec_s) terr = norm_tile_terrain(spec_s);
    if (terr == SH_TERRAIN_NONE && tkey) terr = norm_tile_terrain(tkey);
    if (terr != SH_TERRAIN_NONE) t.terrain = terr;

    uint8_t spec = norm_tile_special(spec_s);
    if (spec == SH_SPECIAL_NONE && tkey) spec = norm_tile_special(tkey);
    if (spec != SH_SPECIAL_NONE) t.special = spec;

    return t;
}

/* =========================================================================
 * Profession / Attack Profile Resolution (exact match to professions.js)
 * ========================================================================= */

static void resolve_chess_profile(const char *prof, const char *sub,
                                  const char *data_dmg_type, const char *data_atk_kind,
                                  const char *data_proj, bool has_can_hit_fly, bool data_can_hit_fly,
                                  const char *data_prio, double data_splash,
                                  bool is_token, double base_atk,
                                  ShAttackProfile *out) {
    memset(out, 0, sizeof(*out));
    out->dmg_type = SH_DMG_PHYS;
    out->priority = SH_PRIO_NONE;
    out->max_targets = 1;
    out->multi_hit = 1;
    out->dmg_mul = 1.0;
    out->splash_mul = 1.0;
    out->elem_id = -1;

    const char *proj = "none";
    bool is_boomerang = false;
    bool is_fortress = false;

    /* 1. PROFESSION_DEFAULTS */
    if (prof) {
        if (str_ieq(prof, "SNIPER")) {
            out->ranged = true; out->dmg_type = SH_DMG_PHYS; proj = "arrow"; out->can_hit_fly = true;
        } else if (str_ieq(prof, "CASTER")) {
            out->ranged = true; out->dmg_type = SH_DMG_ARTS; proj = "bolt"; out->can_hit_fly = true;
        } else if (str_ieq(prof, "MEDIC")) {
            out->ranged = true; out->dmg_type = SH_DMG_HEAL; proj = "orb"; out->can_hit_fly = true; out->is_heal = true;
        } else if (str_ieq(prof, "SUPPORT")) {
            out->ranged = true; out->dmg_type = SH_DMG_ARTS; proj = "bolt"; out->can_hit_fly = true;
        }
    }

    /* 2. SUB table overrides */
    if (sub && *sub) {
        if (str_ieq(sub, "fastshot")) {
            out->priority = SH_PRIO_FLY;
        } else if (str_ieq(sub, "longrange")) {
            out->priority = SH_PRIO_LOW_DEF;
        } else if (str_ieq(sub, "aoesniper")) {
            out->splash_radius = 1.1; proj = "bomb";
        } else if (str_ieq(sub, "bombarder")) {
            out->splash_radius = 0.9; proj = "bomb"; out->ground_only = true; out->can_hit_fly = false;
        } else if (str_ieq(sub, "loopshooter")) {
            proj = "boomerang"; is_boomerang = true;
        } else if (str_ieq(sub, "reaperrange")) {
            out->all_in_range = true;
        } else if (str_ieq(sub, "splashcaster")) {
            out->splash_radius = 1.1;
        } else if (str_ieq(sub, "blastcaster")) {
            out->range_aoe = true;
        } else if (str_ieq(sub, "chain")) {
            out->max_targets = 3;
        } else if (str_ieq(sub, "funnel")) {
            proj = "drone";
        } else if (str_ieq(sub, "phalanx")) {
            out->no_attack_unless_skill = true; out->range_aoe = true;
        } else if (str_ieq(sub, "ringhealer") || str_ieq(sub, "chainhealer")) {
            out->is_heal = true; out->max_targets = 3;
        } else if (str_ieq(sub, "incantationmedic")) {
            out->dmg_type = SH_DMG_ARTS; proj = "bolt"; out->is_heal = false;
        } else if (str_ieq(sub, "bard")) {
            out->no_attack = true; out->dmg_type = SH_DMG_HEAL; out->is_heal = false;
        } else if (str_ieq(sub, "craftsman")) {
            out->ranged = false; out->dmg_type = SH_DMG_PHYS; proj = "none"; out->can_hit_fly = false;
        } else if (str_ieq(sub, "shotprotector")) {
            out->ranged = true; out->can_hit_fly = true; proj = "arrow";
        } else if (str_ieq(sub, "fortress")) {
            is_fortress = true; out->splash_radius = 1.0; proj = "bomb"; out->can_hit_fly = false; out->ground_only = true;
        } else if (str_ieq(sub, "hammer")) {
            out->splash_radius = 1.0; out->splash_mul = 0.5;
        } else if (str_ieq(sub, "librator")) {
            out->no_attack_unless_skill = true;
        } else if (str_ieq(sub, "lord") || str_ieq(sub, "agent") || str_ieq(sub, "hookmaster") || str_ieq(sub, "skywalker")) {
            out->can_hit_fly = true;
        } else if (str_ieq(sub, "reaper") || str_ieq(sub, "stalker")) {
            out->all_in_range = true;
        } else if (str_ieq(sub, "sword") || str_ieq(sub, "swordmaster")) {
            out->multi_hit = 2;
        } else if (str_ieq(sub, "artsfghter")) {
            out->dmg_type = SH_DMG_ARTS;
        } else if (str_ieq(sub, "alchemist")) {
            out->ranged = true; out->can_hit_fly = true; proj = "lob";
        } else if (str_ieq(sub, "traper")) {
            out->ranged = true; out->can_hit_fly = false; proj = "none";
        }
    }

    /* 3. Data-provided overrides */
    bool dmg_is_none = false;
    if (data_dmg_type && *data_dmg_type) {
        out->dmg_type = parse_dmg_type(data_dmg_type, out->dmg_type, &dmg_is_none);
    }
    if (data_atk_kind && *data_atk_kind) {
        if (str_ieq(data_atk_kind, "ranged") || str_ieq(data_atk_kind, "melee")) {
            out->ranged = str_ieq(data_atk_kind, "ranged");
            if (data_proj && *data_proj) proj = data_proj;
            if (has_can_hit_fly) out->can_hit_fly = data_can_hit_fly;
            else if (out->ranged) out->can_hit_fly = true;
        } else if (str_ieq(data_atk_kind, "heal")) {
            out->ranged = true;
            out->dmg_type = SH_DMG_HEAL;
            out->is_heal = true;
        } else if (str_ieq(data_atk_kind, "none")) {
            if (!out->no_attack && !out->no_attack_unless_skill) out->no_attack_unless_skill = true;
        }
    }

    if (data_prio && *data_prio) {
        uint8_t pr = parse_priority(data_prio);
        if (pr != SH_PRIO_NONE) out->priority = pr;
    }
    if (data_splash > 0.0) out->splash_radius = data_splash;

    if (is_boomerang && out->ranged) proj = "boomerang";
    if (is_token && base_atk <= 0.0) out->no_attack = true;
    if (out->dmg_type == SH_DMG_HEAL && !out->no_attack) out->is_heal = true;
    if (out->dmg_type != SH_DMG_HEAL) out->is_heal = false;
    if (dmg_is_none) out->no_attack = true;
    if (is_fortress || out->ground_only) {
        out->can_hit_fly = false;
        out->ground_only = true;
    }
    if (out->range_aoe) {
        out->all_in_range = true;
        if (out->ranged) proj = "beam";
    }
    out->projectile_speed = out->ranged ? projectile_speed_for(proj) : 0.0;
}

/* =========================================================================
 * Individual Dataset Loaders
 * ========================================================================= */

typedef struct PoolOverride {
    char id[48];
    int32_t copies;
} PoolOverride;

static void load_config(const char *dir, ShDataStore *ds,
                        PoolOverride *overrides, int32_t *override_count, int32_t max_overrides) {
    /* Defaults */
    ds->config.lp_cap_per_round = 10;
    ds->config.boss_overtime_after = 150.0;
    ds->config.boss_overtime_drain_per_sec = 1.0;
    ds->config.dp_init = 10.0;
    ds->config.dp_per_sec = 1.0;
    ds->config.dp_max = 99.0;
    ds->config.default_start_lp = 28;
    ds->config.deploy_cap = 8;
    ds->config.bench_size = 10;
    ds->config.store_cnt_max = 6;
    ds->config.refresh_price = 1;
    ds->config.hidden_core_single = 350;
    ds->config.hidden_core_multi = 1200;
    static const int32_t def_pool[7] = { 0, 12, 14, 18, 16, 8, 5 };
    static const int32_t def_ipool[7] = { 0, 4, 6, 7, 8, 7, 3 };
    memcpy(ds->config.pool_copies_by_tier, def_pool, sizeof(def_pool));
    memcpy(ds->config.item_pool_copies_by_tier, def_ipool, sizeof(def_ipool));

    ShJsonArena a;
    uint32_t root = UINT32_MAX;
    if (!load_json_file(dir, "config.json", &a, &root)) return;

    copy_cstr(ds->config.season, sizeof(ds->config.season), jstr(&a, jobj_get(&a, root, "season"), ""));
    ds->config.lp_cap_per_round = jint(&a, jobj_get(&a, root, "lpCapPerRound"), ds->config.lp_cap_per_round);
    ds->config.boss_overtime_after = jnum(&a, jobj_get(&a, root, "bossOvertimeAfter"), ds->config.boss_overtime_after);
    ds->config.boss_overtime_drain_per_sec = jnum(&a, jobj_get(&a, root, "bossOvertimeDrainPerSec"), ds->config.boss_overtime_drain_per_sec);

    uint32_t dp = jobj_get(&a, root, "dp");
    if (dp != UINT32_MAX) {
        ds->config.dp_init = jnum(&a, jobj_get(&a, dp, "init"), ds->config.dp_init);
        ds->config.dp_per_sec = jnum(&a, jobj_get(&a, dp, "perSec"), ds->config.dp_per_sec);
        ds->config.dp_max = jnum(&a, jobj_get(&a, dp, "max"), ds->config.dp_max);
    }

    uint32_t hc = jobj_get(&a, root, "hiddenCore");
    if (hc != UINT32_MAX) {
        ds->config.hidden_core_single = jint(&a, jobj_get(&a, hc, "single"), ds->config.hidden_core_single);
        ds->config.hidden_core_multi = jint(&a, jobj_get(&a, hc, "multi"), ds->config.hidden_core_multi);
    }

    uint32_t ec = jobj_get(&a, root, "economy");
    if (ec != UINT32_MAX) {
        ds->config.default_start_lp = jint(&a, jobj_get(&a, ec, "defaultStartLp"), ds->config.default_start_lp);
        ds->config.deploy_cap = jint(&a, jobj_get(&a, ec, "deployCap"), ds->config.deploy_cap);
        ds->config.bench_size = jint(&a, jobj_get(&a, ec, "benchSize"), ds->config.bench_size);
        ds->config.store_cnt_max = jint(&a, jobj_get(&a, ec, "storeCntMax"), ds->config.store_cnt_max);
        ds->config.refresh_price = jint(&a, jobj_get(&a, ec, "refreshPrice"), ds->config.refresh_price);

        uint32_t pc = jobj_get(&a, ec, "poolCopies");
        if (pc != UINT32_MAX) {
            for (int t = 1; t <= SH_DATA_MAX_TIERS; t++) {
                char kbuf[4] = { (char)('0' + t), '\0', '\0', '\0' };
                ds->config.pool_copies_by_tier[t] = jint(&a, jobj_get(&a, pc, kbuf), ds->config.pool_copies_by_tier[t]);
            }
        }
        uint32_t ipc = jobj_get(&a, ec, "itemPoolCopies");
        if (ipc != UINT32_MAX) {
            for (int t = 1; t <= SH_DATA_MAX_TIERS; t++) {
                char kbuf[4] = { (char)('0' + t), '\0', '\0', '\0' };
                ds->config.item_pool_copies_by_tier[t] = jint(&a, jobj_get(&a, ipc, kbuf), ds->config.item_pool_copies_by_tier[t]);
            }
        }
        uint32_t pco = jobj_get(&a, ec, "poolCopiesOverrides");
        const ShJsonVal *pcov = jval(&a, pco);
        if (pcov && pcov->type == SHJ_OBJ && overrides && override_count) {
            const ShJsonPair *pairs = a.obj_pairs + pcov->u.off;
            for (uint32_t i = 0; i < pcov->len && *override_count < max_overrides; i++) {
                PoolOverride *ov = &overrides[(*override_count)++];
                copy_str(ov->id, sizeof(ov->id), a.str_buf + pairs[i].key_off, pairs[i].key_len);
                ov->copies = jint(&a, pairs[i].val_idx, 0);
            }
        }
    }

    json_arena_free(&a);
}

static bool load_stages(const char *dir, ShDataStore *ds) {
    ShJsonArena a;
    uint32_t root = UINT32_MAX;
    if (!load_json_file(dir, "stages.json", &a, &root)) return false;

    const ShJsonVal *rv = jval(&a, root);
    if (!rv || rv->type != SHJ_OBJ) { json_arena_free(&a); return false; }

    const ShJsonPair *pairs = a.obj_pairs + rv->u.off;
    for (uint32_t i = 0; i < rv->len && ds->stage_count < SH_DATA_MAX_STAGES; i++) {
        uint32_t sval = pairs[i].val_idx;
        const ShJsonVal *sv = jval(&a, sval);
        if (!sv || sv->type != SHJ_OBJ) continue;

        int32_t idx = ds->stage_count++;
        ShStageDef *st = &ds->stages[idx];
        memset(st, 0, sizeof(*st));

        const char *id = jstr(&a, jobj_get(&a, sval, "id"), a.str_buf + pairs[i].key_off);
        copy_cstr(st->id, sizeof(st->id), id);
        copy_cstr(st->name, sizeof(st->name), jstr(&a, jobj_get(&a, sval, "name"), id));
        st->weight = jint(&a, jobj_get(&a, sval, "weight"), 0);
        st->active = jbool(&a, jobj_get(&a, sval, "active"), true);

        const char *row_ptrs[SH_ROWS];
        int32_t row_count = 0;
        uint32_t rows_idx = jobj_get(&a, sval, "rows");
        const ShJsonVal *rowsv = jval(&a, rows_idx);
        if (rowsv && rowsv->type == SHJ_ARR) {
            for (uint32_t r = 0; r < rowsv->len && r < SH_ROWS; r++) {
                const char *line = jstr(&a, a.arr_elems[rowsv->u.off + r], "");
                copy_cstr(st->rows[r], sizeof(st->rows[r]), line);
                row_ptrs[r] = st->rows[r];
                row_count++;
            }
        }
        for (int32_t r = row_count; r < SH_ROWS; r++) {
            memset(st->rows[r], 'X', SH_COLS);
            st->rows[r][SH_COLS] = '\0';
            row_ptrs[r] = st->rows[r];
        }

        /* Build and prewarm stage ShGrid */
        ShRect full_rect = { 0, SH_ROWS - 1, 0, SH_COLS - 1 };
        sh_grid_init(&st->grid, full_rect);
        sh_grid_load_default_rows(&st->grid, row_ptrs, SH_ROWS);

        uint32_t legend_idx = jobj_get(&a, sval, "tiles");
        if (legend_idx == UINT32_MAX) legend_idx = jobj_get(&a, sval, "legend");
        const ShJsonVal *lv = jval(&a, legend_idx);
        if (lv && lv->type == SHJ_OBJ) {
            for (int32_t r = 0; r < SH_ROWS; r++) {
                for (int32_t c = 0; c < SH_COLS; c++) {
                    char gkey[2] = { st->rows[r][c], '\0' };
                    uint32_t lentry = jobj_get(&a, legend_idx, gkey);
                    if (lentry != UINT32_MAX) {
                        ShTile cur = st->grid.tiles[r * SH_COLS + c];
                        ShTile updated = apply_legend_entry(cur, &a, lentry);
                        sh_grid_set_tile(&st->grid, r, c, updated);
                    }
                }
            }
        }
        sh_grid_finalize_tiles(&st->grid);
        sh_grid_prewarm(&st->grid);

        /* Devices */
        uint32_t devs_idx = jobj_get(&a, sval, "devices");
        const ShJsonVal *devsv = jval(&a, devs_idx);
        if (devsv && devsv->type == SHJ_ARR) {
            for (uint32_t d = 0; d < devsv->len && st->device_count < SH_DATA_MAX_STAGE_DEVICES; d++) {
                uint32_t dv = a.arr_elems[devsv->u.off + d];
                if (!jval(&a, dv) || jval(&a, dv)->type != SHJ_OBJ) continue;
                ShStageDevice *dev = &st->devices[st->device_count++];
                memset(dev, 0, sizeof(*dev));
                copy_cstr(dev->key, sizeof(dev->key), jstr(&a, jobj_get(&a, dv, "key"), ""));
                int32_t dr = -1, dc = -1;
                if (!jpair_rc(&a, jobj_get(&a, dv, "pos"), &dr, &dc)) {
                    dr = jint(&a, jobj_get(&a, dv, "row"), -1);
                    dc = jint(&a, jobj_get(&a, dv, "col"), -1);
                }
                dev->r = dr;
                dev->c = dc;
                dev->dir = parse_dir_str(jstr(&a, jobj_get(&a, dv, "dir"), "UP"));
                dev->hidden = jbool(&a, jobj_get(&a, dv, "hidden"), false);
                dev->active = jbool(&a, jobj_get(&a, dv, "active"), true);
                const char *role = jstr(&a, jobj_get(&a, dv, "role"), NULL);
                if (!role) role = jstr(&a, jobj_get(&a, dv, "type"), "");
                copy_cstr(dev->type, sizeof(dev->type), role);
            }
        }

        ht_insert(ds->ht_stages, SH_DATA_HT_STAGES, st->id, idx);
    }

    json_arena_free(&a);
    return true;
}

static uint32_t parse_enemy_tag_bit(const char *t) {
    if (!t) return 0u;
    if (str_ieq(t, "animated")) return SH_ETAG_ANIMATED;
    if (str_ieq(t, "collapsal")) return SH_ETAG_COLLAPSAL;
    if (str_ieq(t, "drone")) return SH_ETAG_DRONE;
    if (str_ieq(t, "infection")) return SH_ETAG_INFECTION;
    if (str_ieq(t, "machine")) return SH_ETAG_MACHINE;
    if (str_ieq(t, "mutant")) return SH_ETAG_MUTANT;
    if (str_ieq(t, "origen")) return SH_ETAG_ORIGEN;
    if (str_ieq(t, "originiumartscraft")) return SH_ETAG_ORIGINIUMARTS;
    if (str_ieq(t, "sarkaz")) return SH_ETAG_SARKAZ;
    if (str_ieq(t, "seamonster")) return SH_ETAG_SEAMONSTER;
    return 0u;
}

static uint64_t scan_enemy_ability_text(const char *txt) {
    if (!txt || !*txt) return 0u;
    uint64_t f = 0u;
    if (strstr(txt, "\xe9\x9a\x90\xe5\x8c\xbf") != NULL) f |= SH_EAB_STEALTH;      /* 隐匿 */
    if (strstr(txt, "\xe4\xb8\x8d\xe5\x8f\xaf\xe9\x98\xbb\xe6\x8c\xa1") != NULL ||
        strstr(txt, "\xe6\x97\xa0\xe6\xb3\x95\xe8\xa2\xab\xe9\x98\xbb\xe6\x8c\xa1") != NULL) {
        f |= SH_EAB_UNBLOCKABLE; /* 不可阻挡 / 无法被阻挡 */
    }
    if (strstr(txt, "\xe4\xbd\x8e\xe7\xa9\xba") != NULL ||
        strstr(txt, "\xe6\x82\xac\xe6\xb5\xae") != NULL) f |= SH_EAB_FLOAT;       /* 低空 / 悬浮 */
    if (strstr(txt, "\xe8\x87\xaa\xe7\x88\x86") != NULL ||
        strstr(txt, "\xe7\x88\x86\xe7\x82\xb8") != NULL) f |= SH_EAB_EXPLODE;     /* 自爆 / 爆炸 */
    if (strstr(txt, "\xe5\x88\x86\xe8\xa3\x82") != NULL) f |= SH_EAB_SPLIT;       /* 分裂 */
    if (strstr(txt, "\xe6\x8a\xa4\xe7\x9b\xbe") != NULL) f |= SH_EAB_SHIELD;      /* 护盾 */
    if (strstr(txt, "\xe6\xb2\xbb\xe7\x96\x97") != NULL ||
        strstr(txt, "\xe6\x81\xa2\xe5\xa4\x8d") != NULL) f |= SH_EAB_HEAL;        /* 治疗 / 恢复 */
    if (strstr(txt, "\xe9\x87\x8d\xe7\x94\x9f") != NULL ||
        strstr(txt, "\xe5\xa4\x8d\xe6\xb4\xbb") != NULL) f |= SH_EAB_REVIVE;      /* 重生 / 复活 */
    if (strstr(txt, "\xe5\x85\x83\xe7\xb4\xa0") != NULL ||
        strstr(txt, "\xe7\x81\xbc\xe7\x87\x83") != NULL ||
        strstr(txt, "\xe7\xa5\x9e\xe7\xbb\x8f") != NULL ||
        strstr(txt, "\xe5\x87\x8b\xe4\xba\xa1") != NULL ||
        strstr(txt, "\xe4\xbe\xb5\xe8\x9a\x80") != NULL) f |= SH_EAB_ELEMENTAL;   /* 元素/灼燃/神经/凋亡/侵蚀 */
    if (strstr(txt, "\xe5\x91\xa8\xe5\x9b\xb4") != NULL ||
        strstr(txt, "\xe5\x85\xa8\xe5\x9c\xba") != NULL) f |= SH_EAB_AURA;        /* 周围 / 全场 */
    return f;
}

static bool load_enemies(const char *dir, ShDataStore *ds) {
    ShJsonArena a;
    uint32_t root = UINT32_MAX;
    if (!load_json_file(dir, "enemies.json", &a, &root)) return false;

    const ShJsonVal *rv = jval(&a, root);
    if (!rv || rv->type != SHJ_OBJ) { json_arena_free(&a); return false; }

    const ShJsonPair *pairs = a.obj_pairs + rv->u.off;
    for (uint32_t i = 0; i < rv->len && ds->enemy_count < SH_DATA_MAX_ENEMIES; i++) {
        uint32_t eval = pairs[i].val_idx;
        const ShJsonVal *ev = jval(&a, eval);
        if (!ev || ev->type != SHJ_OBJ) continue;

        int32_t idx = ds->enemy_count++;
        ShEnemyDef *ed = &ds->enemies[idx];
        memset(ed, 0, sizeof(*ed));

        const char *key = jstr(&a, jobj_get(&a, eval, "key"), a.str_buf + pairs[i].key_off);
        copy_cstr(ed->key, sizeof(ed->key), key);
        copy_cstr(ed->name, sizeof(ed->name), jstr(&a, jobj_get(&a, eval, "name"), key));

        const char *rank_s = jstr(&a, jobj_get(&a, eval, "rank"), "NORMAL");
        if (str_ieq(rank_s, "BOSS")) {
            ed->rank = SH_RANK_BOSS;
            ed->ability_flags |= SH_EAB_BOSS;
        } else if (str_ieq(rank_s, "ELITE")) {
            ed->rank = SH_RANK_ELITE;
            ed->ability_flags |= SH_EAB_ELITE;
        } else {
            ed->rank = SH_RANK_NORMAL;
        }

        uint32_t st_idx = jobj_get(&a, eval, "stats");
        if (st_idx == UINT32_MAX) st_idx = eval;

        double range_rad = jnum(&a, jobj_get(&a, st_idx, "rangeRadius"), 0.0);
        if (range_rad < 0.0) range_rad = 0.0;

        const char *apply_way = jstr(&a, jobj_get(&a, eval, "applyWay"), range_rad > 0.0 ? "RANGED" : "MELEE");
        ed->apply_way_melee = str_ieq(apply_way, "MELEE");
        ed->not_count_in_total = jbool(&a, jobj_get(&a, eval, "notCountInTotal"), false);
        ed->static_body = jbool(&a, jobj_get(&a, eval, "staticBody"), false);
        if (ed->not_count_in_total) ed->ability_flags |= SH_EAB_NOT_COUNT_IN_TOTAL;
        if (ed->static_body) ed->ability_flags |= SH_EAB_STATIC_BODY;
        if (jbool(&a, jobj_get(&a, eval, "tokenOnly"), false)) ed->ability_flags |= SH_EAB_TOKEN_ONLY;

        const char *motion_s = jstr(&a, jobj_get(&a, st_idx, "motion"), "WALK");
        ed->motion = str_ieq(motion_s, "FLY") ? SH_MOTION_FLY : SH_MOTION_GROUND;
        if (ed->motion == SH_MOTION_FLY || jbool(&a, jobj_get(&a, eval, "isFlyEnemy"), false)) {
            ed->ability_flags |= SH_EAB_FLY;
        }

        /* ShUnitBase */
        double max_hp = jnum(&a, jobj_get(&a, st_idx, "maxHp"), 1000.0);
        if (max_hp < 1.0) max_hp = 1.0;
        double atk = jnum(&a, jobj_get(&a, st_idx, "atk"), 0.0);
        if (atk < 0.0) atk = 0.0;
        double def = jnum(&a, jobj_get(&a, st_idx, "def"), 0.0);
        if (def < 0.0) def = 0.0;
        double res = jnum(&a, jobj_get(&a, st_idx, "res"), 0.0);
        if (res < 0.0) res = 0.0;
        double aspd = jnum(&a, jobj_get(&a, st_idx, "aspd"), 100.0);
        if (aspd == 0.0) aspd = 100.0;
        double bat = jnum(&a, jobj_get(&a, st_idx, "bat"), 2.0);
        if (bat < 0.1) bat = 0.1;
        double mspd = jnum(&a, jobj_get(&a, st_idx, "moveSpeed"), 1.0);
        if (mspd < 0.0) mspd = 0.0;

        ed->lpr = jint(&a, jobj_get(&a, st_idx, "lpr"), 1);
        int32_t bcnt = jint(&a, jobj_get(&a, st_idx, "blockCnt"), 1);
        if (bcnt < 1) bcnt = 1;
        ed->block_weight = bcnt;

        ed->base.max_hp = max_hp;
        ed->base.atk = atk;
        ed->base.def = def;
        ed->base.res = res;
        ed->base.aspd = aspd;
        ed->base.bat = bat;
        ed->base.block_cnt = 0.0;
        ed->base.move_speed = mspd;
        ed->base.sp_recovery = 0.0;
        ed->base.taunt_level = jnum(&a, jobj_get(&a, st_idx, "tauntLevel"), 0.0);
        ed->base.mass_level = jnum(&a, jobj_get(&a, st_idx, "massLevel"), 1.0);
        ed->base.hp_recovery_per_sec = jnum(&a, jobj_get(&a, st_idx, "hpRecoveryPerSec"), 0.0);
        ed->base.range_radius = range_rad;
        ed->base.ep_damage_resistance = jnum(&a, jobj_get(&a, st_idx, "elementDmgRes"), 0.0);
        ed->base.immunities = parse_immunities(&a, jobj_get(&a, st_idx, "immunities"),
                                               jobj_get(&a, st_idx, "otherImmunities"));
        ed->base.melee_apply = ed->apply_way_melee;
        ed->base.rank = ed->rank;

        /* Attack animation clip / windup */
        uint32_t anim_idx = jobj_get(&a, eval, "attackAnim");
        if (anim_idx != UINT32_MAX && jval(&a, anim_idx)->type == SHJ_OBJ) {
            double dur = jnum(&a, jobj_get(&a, anim_idx, "dur"), 0.0);
            if (dur > 0.0) {
                ed->base.attack_clip = dur;
                uint32_t hit_idx = jobj_get(&a, anim_idx, "hit");
                const ShJsonVal *hv = jval(&a, hit_idx);
                if (hv && hv->type == SHJ_NUM && isfinite(hv->u.num)) {
                    double h = hv->u.num;
                    if (h < 0.0) h = 0.0;
                    if (h > dur) h = dur;
                    ed->base.attack_windup = h;
                } else {
                    ed->base.attack_windup = dur * 0.5;
                }
            }
        }

        /* Hit area (giant units) */
        uint32_t ha_idx = jobj_get(&a, eval, "hitArea");
        if (ha_idx != UINT32_MAX && jval(&a, ha_idx)->type == SHJ_OBJ) {
            double w = jnum(&a, jobj_get(&a, ha_idx, "w"), 0.0);
            double h = jnum(&a, jobj_get(&a, ha_idx, "h"), 0.0);
            if (w > 0.0 && h > 0.0) {
                ed->hit_area.w = w;
                ed->hit_area.h = h;
                ed->hit_area.dx = jnum(&a, jobj_get(&a, ha_idx, "dx"), 0.0);
                ed->hit_area.dy = jnum(&a, jobj_get(&a, ha_idx, "dy"), 0.0);
                ed->hit_area.active = true;
                ed->ability_flags |= SH_EAB_HAS_HIT_AREA;
            }
        }

        /* Attack profile */
        bool dmg_none = false;
        uint8_t dt = parse_dmg_type(jstr(&a, jobj_get(&a, st_idx, "dmgType"), "phys"), SH_DMG_PHYS, &dmg_none);
        if (str_ieq(apply_way, "NONE")) dmg_none = true;
        ed->profile.dmg_type = dt;
        ed->profile.priority = SH_PRIO_NONE;
        ed->profile.ranged = (range_rad > 0.0 && !ed->apply_way_melee);
        ed->profile.no_attack = dmg_none;
        ed->profile.max_targets = 1;
        ed->profile.multi_hit = 1;
        ed->profile.dmg_mul = 1.0;
        ed->profile.splash_mul = 1.0;
        ed->profile.projectile_speed = ed->profile.ranged ? 10.0 : 0.0;
        ed->profile.elem_id = -1;
        if (ed->profile.ranged) ed->ability_flags |= SH_EAB_RANGED;
        if (ed->profile.no_attack) ed->ability_flags |= SH_EAB_NO_ATTACK;
        if (dt == SH_DMG_ARTS) ed->ability_flags |= SH_EAB_ARTS_DMG;

        /* Tags */
        uint32_t tags_idx = jobj_get(&a, eval, "tags");
        const ShJsonVal *tv = jval(&a, tags_idx);
        if (tv && tv->type == SHJ_ARR) {
            for (uint32_t t = 0; t < tv->len; t++) {
                ed->ability_tags |= parse_enemy_tag_bit(jstr(&a, a.arr_elems[tv->u.off + t], NULL));
            }
        }

        /* Abilities text scan */
        uint32_t ab_idx = jobj_get(&a, eval, "abilities");
        const ShJsonVal *abv = jval(&a, ab_idx);
        if (abv && abv->type == SHJ_ARR) {
            for (uint32_t k = 0; k < abv->len; k++) {
                uint32_t ael = a.arr_elems[abv->u.off + k];
                const char *txt = jstr(&a, jobj_get(&a, ael, "text"), NULL);
                ed->ability_flags |= scan_enemy_ability_text(txt);
            }
        }
        ed->ability_flags |= scan_enemy_ability_text(jstr(&a, jobj_get(&a, eval, "desc"), NULL));

        /* Talents & skills blackboard */
        uint32_t tal_idx = jobj_get(&a, eval, "talents");
        if (tal_idx != UINT32_MAX && jval(&a, tal_idx)->type == SHJ_OBJ) {
            uint32_t tbb = jobj_get(&a, tal_idx, "bb");
            const ShJsonVal *tbbv = jval(&a, tbb);
            if (tbbv && tbbv->type == SHJ_OBJ && tbbv->len > 0) {
                ed->ability_flags |= SH_EAB_HAS_TALENT;
                parse_bb_object(&a, tbb, ed->bb, &ed->bb_count);
            }
        }

        uint32_t sks_idx = jobj_get(&a, eval, "skills");
        const ShJsonVal *sksv = jval(&a, sks_idx);
        if (sksv && sksv->type == SHJ_ARR && sksv->len > 0) {
            ed->ability_flags |= SH_EAB_HAS_SKILLS;
            for (uint32_t k = 0; k < sksv->len; k++) {
                uint32_t skel = a.arr_elems[sksv->u.off + k];
                parse_bb_object(&a, jobj_get(&a, skel, "bb"), ed->bb, &ed->bb_count);
            }
        }

        uint32_t sum_idx = jobj_get(&a, eval, "summons");
        const ShJsonVal *sumv = jval(&a, sum_idx);
        if (sumv && sumv->type == SHJ_ARR && sumv->len > 0) {
            ed->ability_flags |= SH_EAB_HAS_SUMMONS;
        }

        ht_insert(ds->ht_enemies, SH_DATA_HT_ENEMIES, ed->key, idx);
    }

    json_arena_free(&a);
    return true;
}

static uint8_t parse_cp_type(const char *s) {
    if (!s) return SH_LEG_MOVE;
    if (str_contains_ci(s, "DISAPPEAR")) return SH_LEG_DISAPPEAR;
    if (str_contains_ci(s, "APPEAR")) return SH_LEG_APPEAR;
    if (str_contains_ci(s, "WAIT")) return SH_LEG_WAIT;
    return SH_LEG_MOVE;
}

static void apply_portal_appear(ShWaveRoute *rt) {
    for (int32_t i = 0; i < rt->checkpoint_count; i++) {
        if (rt->checkpoints[i].type != SH_LEG_DISAPPEAR) continue;
        int32_t j = i + 1;
        while (j < rt->checkpoint_count && rt->checkpoints[j].type == SH_LEG_WAIT) j++;
        if (j < rt->checkpoint_count && rt->checkpoints[j].type == SH_LEG_MOVE &&
            rt->checkpoint_count < SH_DATA_MAX_WAVE_CKPTS) {
            for (int32_t k = rt->checkpoint_count; k > j; k--) {
                rt->checkpoints[k] = rt->checkpoints[k - 1];
            }
            rt->checkpoints[j].type = SH_LEG_APPEAR;
            rt->checkpoints[j].r = rt->checkpoints[j + 1].r;
            rt->checkpoints[j].c = rt->checkpoints[j + 1].c;
            rt->checkpoints[j].wait_time = 0.0;
            rt->checkpoint_count++;
        }
    }
}

static bool load_waves(const char *dir, ShDataStore *ds) {
    ShJsonArena a;
    uint32_t root = UINT32_MAX;
    if (!load_json_file(dir, "waves.json", &a, &root)) return false;

    const ShJsonVal *rv = jval(&a, root);
    if (!rv || rv->type != SHJ_OBJ) { json_arena_free(&a); return false; }

    const ShJsonPair *pairs = a.obj_pairs + rv->u.off;
    for (uint32_t i = 0; i < rv->len && ds->wave_count < SH_DATA_MAX_WAVES; i++) {
        uint32_t wval = pairs[i].val_idx;
        const ShJsonVal *wv = jval(&a, wval);
        if (!wv || wv->type != SHJ_OBJ) continue;

        int32_t idx = ds->wave_count++;
        ShWaveDef *wd = &ds->waves[idx];
        memset(wd, 0, sizeof(*wd));

        const char *id = jstr(&a, jobj_get(&a, wval, "id"), a.str_buf + pairs[i].key_off);
        copy_cstr(wd->id, sizeof(wd->id), id);

        const char *ks = jstr(&a, jobj_get(&a, wval, "kind"), "normal");
        if (str_ieq(ks, "boss")) wd->kind = SH_BATTLE_BOSS;
        else if (str_ieq(ks, "hidden")) wd->kind = SH_BATTLE_HIDDEN;
        else if (str_ieq(ks, "unite") || str_ieq(ks, "escaped")) wd->kind = SH_BATTLE_UNITE;
        else wd->kind = SH_BATTLE_NORMAL;

        wd->solo = jbool(&a, jobj_get(&a, wval, "solo"), false);
        copy_cstr(wd->boss_id, sizeof(wd->boss_id), jstr(&a, jobj_get(&a, wval, "bossId"), ""));
        wd->max_play_time = jnum(&a, jobj_get(&a, wval, "maxPlayTime"), 180.0);

        uint32_t dp = jobj_get(&a, wval, "dp");
        wd->dp_init = (dp != UINT32_MAX) ? jnum(&a, jobj_get(&a, dp, "init"), ds->config.dp_init) : ds->config.dp_init;
        wd->dp_per_sec = (dp != UINT32_MAX) ? jnum(&a, jobj_get(&a, dp, "perSec"), ds->config.dp_per_sec) : ds->config.dp_per_sec;
        wd->dp_max = (dp != UINT32_MAX) ? jnum(&a, jobj_get(&a, dp, "max"), ds->config.dp_max) : ds->config.dp_max;

        wd->char_limit = jint(&a, jobj_get(&a, wval, "characterLimit"), ds->config.deploy_cap);
        wd->move_mul = jnum(&a, jobj_get(&a, wval, "moveMultiplier"), SH_MOVE_SCALE);

        /* Routes */
        uint32_t rts_idx = jobj_get(&a, wval, "routes");
        const ShJsonVal *rtsv = jval(&a, rts_idx);
        if (rtsv && rtsv->type == SHJ_ARR) {
            for (uint32_t r = 0; r < rtsv->len && wd->route_count < SH_DATA_MAX_WAVE_ROUTES; r++) {
                uint32_t rel = a.arr_elems[rtsv->u.off + r];
                if (!jval(&a, rel) || jval(&a, rel)->type != SHJ_OBJ) continue;

                ShWaveRoute *rt = &wd->routes[wd->route_count++];
                memset(rt, 0, sizeof(*rt));

                const char *ms = jstr(&a, jobj_get(&a, rel, "motion"), "WALK");
                rt->motion = str_starts_ci(ms, "F") ? SH_MOTION_FLY : SH_MOTION_GROUND;

                int32_t sr = 0, sc = 0, er = 0, ec = 0;
                jpair_rc(&a, jobj_get(&a, rel, "start"), &sr, &sc);
                jpair_rc(&a, jobj_get(&a, rel, "end"), &er, &ec);
                rt->start_r = (int16_t)sr;
                rt->start_c = (int16_t)sc;
                rt->end_r = (int16_t)er;
                rt->end_c = (int16_t)ec;

                /* Prefer steps[] (preserves wait/disappear/appear), else checkpoints[] */
                uint32_t steps_idx = jobj_get(&a, rel, "steps");
                const ShJsonVal *stsv = jval(&a, steps_idx);
                if (stsv && stsv->type == SHJ_ARR && stsv->len > 0) {
                    for (uint32_t k = 0; k < stsv->len && rt->checkpoint_count < SH_DATA_MAX_WAVE_CKPTS; k++) {
                        uint32_t sel = a.arr_elems[stsv->u.off + k];
                        ShWaveCheckpoint *cp = &rt->checkpoints[rt->checkpoint_count++];
                        memset(cp, 0, sizeof(*cp));
                        const char *ts = jstr(&a, jobj_get(&a, sel, "t"), NULL);
                        if (!ts) ts = jstr(&a, jobj_get(&a, sel, "type"), "move");
                        cp->type = parse_cp_type(ts);
                        int32_t cr = 0, cc = 0;
                        if (jpair_rc(&a, jobj_get(&a, sel, "p"), &cr, &cc) ||
                            jpair_rc(&a, jobj_get(&a, sel, "pos"), &cr, &cc)) {
                            cp->r = (int16_t)cr;
                            cp->c = (int16_t)cc;
                        }
                        uint32_t wti = jobj_get(&a, sel, "s");
                        if (wti == UINT32_MAX) wti = jobj_get(&a, sel, "time");
                        double wt = jnum(&a, wti, 0.0);
                        cp->wait_time = wt > 0.0 ? wt : 0.0;
                    }
                } else {
                    uint32_t cps_idx = jobj_get(&a, rel, "checkpoints");
                    const ShJsonVal *cpsv = jval(&a, cps_idx);
                    if (cpsv && cpsv->type == SHJ_ARR) {
                        for (uint32_t k = 0; k < cpsv->len && rt->checkpoint_count < SH_DATA_MAX_WAVE_CKPTS; k++) {
                            uint32_t cel = a.arr_elems[cpsv->u.off + k];
                            const ShJsonVal *cv = jval(&a, cel);
                            if (!cv) continue;
                            ShWaveCheckpoint *cp = &rt->checkpoints[rt->checkpoint_count++];
                            memset(cp, 0, sizeof(*cp));
                            if (cv->type == SHJ_ARR && cv->len >= 2) {
                                const ShJsonVal *c0 = jval(&a, a.arr_elems[cv->u.off]);
                                if (c0 && c0->type == SHJ_STR) {
                                    cp->type = parse_cp_type(a.str_buf + c0->u.off);
                                    cp->r = (int16_t)jint(&a, a.arr_elems[cv->u.off + 1], 0);
                                    if (cv->len >= 3) cp->c = (int16_t)jint(&a, a.arr_elems[cv->u.off + 2], 0);
                                    if (cv->len >= 4) cp->wait_time = fmax(0.0, jnum(&a, a.arr_elems[cv->u.off + 3], 0.0));
                                } else {
                                    cp->type = SH_LEG_MOVE;
                                    cp->r = (int16_t)jint(&a, a.arr_elems[cv->u.off], 0);
                                    cp->c = (int16_t)jint(&a, a.arr_elems[cv->u.off + 1], 0);
                                }
                            } else if (cv->type == SHJ_OBJ) {
                                cp->type = parse_cp_type(jstr(&a, jobj_get(&a, cel, "type"), "MOVE"));
                                int32_t cr = 0, cc = 0;
                                if (jpair_rc(&a, jobj_get(&a, cel, "pos"), &cr, &cc) ||
                                    jpair_rc(&a, jobj_get(&a, cel, "position"), &cr, &cc)) {
                                    cp->r = (int16_t)cr;
                                    cp->c = (int16_t)cc;
                                }
                                cp->wait_time = fmax(0.0, jnum(&a, jobj_get(&a, cel, "time"), 0.0));
                            }
                        }
                    }
                }
                apply_portal_appear(rt);
            }
        }

        /* Spawns */
        uint32_t sps_idx = jobj_get(&a, wval, "spawns");
        const ShJsonVal *spsv = jval(&a, sps_idx);
        if (spsv && spsv->type == SHJ_ARR) {
            for (uint32_t s = 0; s < spsv->len && wd->spawn_count < SH_DATA_MAX_WAVE_SPAWNS; s++) {
                uint32_t sel = a.arr_elems[spsv->u.off + s];
                if (!jval(&a, sel) || jval(&a, sel)->type != SHJ_OBJ) continue;
                ShWaveSpawn *sp = &wd->spawns[wd->spawn_count++];
                memset(sp, 0, sizeof(*sp));
                sp->time = fmax(0.0, jnum(&a, jobj_get(&a, sel, "time"), 0.0));
                const char *ekey = jstr(&a, jobj_get(&a, sel, "key"), NULL);
                if (!ekey) ekey = jstr(&a, jobj_get(&a, sel, "enemyKey"), "");
                copy_cstr(sp->enemy_key, sizeof(sp->enemy_key), ekey);
                sp->enemy_idx = sh_data_find_enemy(ds, sp->enemy_key);
                int32_t cnt = jint(&a, jobj_get(&a, sel, "count"), 1);
                sp->count = cnt > 0 ? cnt : 1;
                sp->interval = fmax(0.0, jnum(&a, jobj_get(&a, sel, "interval"), 0.0));
                sp->route_idx = jint(&a, jobj_get(&a, sel, "routeIndex"), 0);
                copy_cstr(sp->tag, sizeof(sp->tag), jstr(&a, jobj_get(&a, sel, "tag"), ""));
            }
        }

        ht_insert(ds->ht_waves, SH_DATA_HT_WAVES, wd->id, idx);
    }

    json_arena_free(&a);
    return true;
}

static void parse_chess_skill(const ShJsonArena *a, uint32_t sk_idx, ShSkill *out,
                              ShBbEntry *bb, int32_t *bb_count) {
    memset(out, 0, sizeof(*out));
    out->dmg_type_override = -1;

    const ShJsonVal *skv = jval(a, sk_idx);
    if (!skv || skv->type != SHJ_OBJ) return;

    const char *skid = jstr(a, jobj_get(a, sk_idx, "skillId"), "");
    if (str_starts_ci(skid, "skcom_withdraw")) return;

    uint32_t sk_bb = jobj_get(a, sk_idx, "bb");
    parse_bb_object(a, sk_bb, bb, bb_count);

    const char *sk_type = jstr(a, jobj_get(a, sk_idx, "skillType"), "MANUAL");
    const char *sp_type = jstr(a, jobj_get(a, sk_idx, "spType"), "INCREASE_WITH_TIME");

    double sp_cost = fmax(0.0, jnum(a, jobj_get(a, sk_idx, "spCost"), 0.0));
    double init_sp = fmax(0.0, jnum(a, jobj_get(a, sk_idx, "initSp"), 0.0));
    double dur = jnum(a, jobj_get(a, sk_idx, "duration"), 0.0);
    if (dur <= 0.0) {
        double bb_dur = sh_data_bb_get(bb, *bb_count, "duration", 0.0);
        if (bb_dur > 0.0) dur = bb_dur;
    }
    if (dur < 0.0) dur = 0.0;

    out->auto_cast = str_ieq(sk_type, "AUTO");
    if (str_contains_ci(sp_type, "ATTACK")) out->sp_type = 1;
    else if (str_contains_ci(sp_type, "DAMAGE") || str_contains_ci(sp_type, "HURT")) out->sp_type = 2;
    else out->sp_type = 0;

    out->sp_cost = sp_cost;
    out->init_sp = init_sp;
    out->sp = init_sp;
    out->duration = dur;

    /* Extract standard numeric skill modifiers from skill.bb */
    out->atk_pct_bonus = sh_data_bb_get(bb, *bb_count, "atk", 0.0);
    out->def_pct_bonus = sh_data_bb_get(bb, *bb_count, "def", 0.0);
    out->aspd_bonus = sh_data_bb_get(bb, *bb_count, "attack_speed", 0.0);

    double dmg_mul = sh_data_bb_get(bb, *bb_count, "atk_scale", 0.0);
    if (dmg_mul <= 0.0) dmg_mul = sh_data_bb_get(bb, *bb_count, "attack@atk_scale", 0.0);
    if (dmg_mul <= 0.0) dmg_mul = sh_data_bb_get(bb, *bb_count, "heal_scale", 0.0);
    if (dmg_mul > 0.0) out->dmg_mul_override = dmg_mul;

    double mt = sh_data_bb_get(bb, *bb_count, "max_target", 0.0);
    if (mt <= 0.0) mt = sh_data_bb_get(bb, *bb_count, "attack@max_target", 0.0);
    if (mt > 0.0) out->max_targets_override = (int32_t)llround(mt);

    if (!str_ieq(sk_type, "PASSIVE") && sp_cost > 0.0) {
        out->enabled = true;
    }
}

static bool load_chess(const char *dir, ShDataStore *ds,
                       const PoolOverride *overrides, int32_t override_count) {
    ShJsonArena a;
    uint32_t root = UINT32_MAX;
    if (!load_json_file(dir, "chess.json", &a, &root)) return false;

    const ShJsonVal *rv = jval(&a, root);
    if (!rv || rv->type != SHJ_OBJ) { json_arena_free(&a); return false; }

    const ShJsonPair *pairs = a.obj_pairs + rv->u.off;
    for (uint32_t i = 0; i < rv->len && ds->chess_count < SH_DATA_MAX_CHESS; i++) {
        uint32_t cval = pairs[i].val_idx;
        const ShJsonVal *cv = jval(&a, cval);
        if (!cv || cv->type != SHJ_OBJ) continue;

        int32_t idx = ds->chess_count++;
        ShChessDef *ch = &ds->chess[idx];
        memset(ch, 0, sizeof(*ch));

        const char *cid = jstr(&a, jobj_get(&a, cval, "chessId"), a.str_buf + pairs[i].key_off);
        copy_cstr(ch->chess_id, sizeof(ch->chess_id), cid);
        copy_cstr(ch->base_id, sizeof(ch->base_id), jstr(&a, jobj_get(&a, cval, "baseId"), cid));
        copy_cstr(ch->golden_id, sizeof(ch->golden_id), jstr(&a, jobj_get(&a, cval, "goldenId"), ""));
        copy_cstr(ch->char_id, sizeof(ch->char_id), jstr(&a, jobj_get(&a, cval, "charId"), ""));
        copy_cstr(ch->name, sizeof(ch->name), jstr(&a, jobj_get(&a, cval, "name"), cid));
        copy_cstr(ch->profession, sizeof(ch->profession), jstr(&a, jobj_get(&a, cval, "profession"), ""));
        copy_cstr(ch->sub_profession, sizeof(ch->sub_profession), jstr(&a, jobj_get(&a, cval, "subProfessionId"), ""));

        ch->is_golden = jbool(&a, jobj_get(&a, cval, "isGolden"), false);
        ch->is_diy = jbool(&a, jobj_get(&a, cval, "isDiy"), false);
        ch->visible = jbool(&a, jobj_get(&a, cval, "visible"), true);
        ch->tier = jint(&a, jobj_get(&a, cval, "tier"), 1);
        ch->price = jint(&a, jobj_get(&a, cval, "price"), 2);

        int32_t pc = (ch->tier >= 1 && ch->tier <= SH_DATA_MAX_TIERS) ? ds->config.pool_copies_by_tier[ch->tier] : 0;
        for (int32_t k = 0; k < override_count; k++) {
            if (strcmp(overrides[k].id, ch->chess_id) == 0 || strcmp(overrides[k].id, ch->base_id) == 0) {
                pc = overrides[k].copies;
                break;
            }
        }
        ch->pool_copies = pc;

        const char *pos_s = jstr(&a, jobj_get(&a, cval, "position"), "MELEE");
        ch->position_ground = !str_ieq(pos_s, "RANGED");

        /* ShUnitBase */
        uint32_t st_idx = jobj_get(&a, cval, "stats");
        double max_hp = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "maxHp"), 1000.0) : 1000.0;
        if (max_hp < 1.0) max_hp = 1.0;
        double aspd = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "aspd"), 100.0) : 100.0;
        if (aspd == 0.0) aspd = 100.0;
        double bat = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "bat"), 1.0) : 1.0;
        if (bat < 0.05) bat = 0.05;

        ch->base.max_hp = max_hp;
        ch->base.atk = (st_idx != UINT32_MAX) ? fmax(0.0, jnum(&a, jobj_get(&a, st_idx, "atk"), 0.0)) : 0.0;
        ch->base.def = (st_idx != UINT32_MAX) ? fmax(0.0, jnum(&a, jobj_get(&a, st_idx, "def"), 0.0)) : 0.0;
        ch->base.res = (st_idx != UINT32_MAX) ? fmax(0.0, jnum(&a, jobj_get(&a, st_idx, "res"), 0.0)) : 0.0;
        ch->base.aspd = aspd;
        ch->base.bat = bat;
        ch->base.block_cnt = (st_idx != UINT32_MAX) ? fmax(0.0, jnum(&a, jobj_get(&a, st_idx, "blockCnt"), 1.0)) : 1.0;
        ch->base.cost = (st_idx != UINT32_MAX) ? fmax(0.0, jnum(&a, jobj_get(&a, st_idx, "cost"), 10.0)) : 10.0;
        ch->base.respawn_time = (st_idx != UINT32_MAX) ? fmax(0.0, jnum(&a, jobj_get(&a, st_idx, "respawnTime"), 70.0)) : 70.0;
        ch->base.sp_recovery = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "spRecovery"), 1.0) : 1.0;
        ch->base.hp_recovery_per_sec = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "hpRecoveryPerSec"), 0.0) : 0.0;
        ch->base.move_speed = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "moveSpeed"), 1.0) : 1.0;
        ch->base.taunt_level = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "tauntLevel"), 0.0) : 0.0;
        ch->base.mass_level = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "massLevel"), 0.0) : 0.0;
        ch->base.immunities = parse_immunities(&a, jobj_get(&a, cval, "immunities"), UINT32_MAX);

        /* Range grid */
        ch->rel_range_count = parse_range_grid(&a, jobj_get(&a, cval, "rangeGrid"),
                                               ch->rel_range_rc, SH_MAX_RANGE_CELLS);
        if (ch->rel_range_count == 0) {
            ch->rel_range_rc[0] = 0; ch->rel_range_rc[1] = 0;
            ch->rel_range_rc[2] = 0; ch->rel_range_rc[3] = 1;
            ch->rel_range_count = 2;
        }

        /* Attack profile */
        uint32_t chf_idx = jobj_get(&a, cval, "canHitFly");
        const ShJsonVal *chfv = jval(&a, chf_idx);
        bool has_chf = (chfv && chfv->type == SHJ_BOOL);
        resolve_chess_profile(ch->profession, ch->sub_profession,
                              jstr(&a, jobj_get(&a, cval, "dmgType"), NULL),
                              jstr(&a, jobj_get(&a, cval, "attackKind"), NULL),
                              jstr(&a, jobj_get(&a, cval, "projectile"), NULL),
                              has_chf, has_chf ? (chfv->bval != 0) : false,
                              jstr(&a, jobj_get(&a, cval, "targetPriority"), NULL),
                              jnum(&a, jobj_get(&a, cval, "splashRadius"), 0.0),
                              false, ch->base.atk, &ch->profile);

        /* Skill + blackboard */
        parse_chess_skill(&a, jobj_get(&a, cval, "skill"), &ch->skill, ch->bb, &ch->bb_count);

        /* Trait blackboard */
        uint32_t tr_idx = jobj_get(&a, cval, "trait");
        if (tr_idx != UINT32_MAX && jval(&a, tr_idx)->type == SHJ_OBJ) {
            parse_bb_object(&a, jobj_get(&a, tr_idx, "bb"), ch->bb, &ch->bb_count);
        }

        /* Official projectile key & 0-based equipped skillIndex for renderer parity */
        const char *proj_s = jstr(&a, jobj_get(&a, cval, "projectile"), "");
        if (proj_s && *proj_s) {
            copy_cstr(ch->projectile, sizeof(ch->projectile), proj_s);
        }
        ch->skill_index = -1;
        uint32_t sk_obj = jobj_get(&a, cval, "skill");
        if (sk_obj != UINT32_MAX && jval(&a, sk_obj)->type == SHJ_OBJ) {
            int32_t ski = jint(&a, jobj_get(&a, sk_obj, "index"), -1);
            if (ski >= 0 && ski <= 15) ch->skill_index = (int8_t)ski;
        }
        if (ch->skill_index < 0) {
            uint32_t bk_obj = jobj_get(&a, cval, "backup");
            if (bk_obj != UINT32_MAX && jval(&a, bk_obj)->type == SHJ_OBJ) {
                int32_t ski = jint(&a, jobj_get(&a, bk_obj, "skillIndex"), -1);
                if (ski >= 0 && ski <= 15) ch->skill_index = (int8_t)ski;
            }
        }

        /* Talents blackboard */
        uint32_t tals_idx = jobj_get(&a, cval, "talents");
        const ShJsonVal *talsv = jval(&a, tals_idx);
        if (talsv && talsv->type == SHJ_ARR) {
            for (uint32_t t = 0; t < talsv->len; t++) {
                uint32_t tel = a.arr_elems[talsv->u.off + t];
                parse_bb_object(&a, jobj_get(&a, tel, "bb"), ch->bb, &ch->bb_count);
            }
        }

        /* Bonds */
        uint32_t bnds_idx = jobj_get(&a, cval, "bonds");
        const ShJsonVal *bndsv = jval(&a, bnds_idx);
        if (bndsv && bndsv->type == SHJ_ARR) {
            for (uint32_t b = 0; b < bndsv->len && ch->bond_count < SH_DATA_MAX_CHESS_BONDS; b++) {
                const char *bid = jstr(&a, a.arr_elems[bndsv->u.off + b], NULL);
                if (bid && *bid) {
                    copy_cstr(ch->bond_ids[ch->bond_count++], sizeof(ch->bond_ids[0]), bid);
                }
            }
        }

        /* Garrisons */
        uint32_t gars_idx = jobj_get(&a, cval, "garrisonIds");
        const ShJsonVal *garsv = jval(&a, gars_idx);
        if (garsv && garsv->type == SHJ_ARR) {
            for (uint32_t g = 0; g < garsv->len && ch->garrison_count < SH_DATA_MAX_CHESS_GARRISONS; g++) {
                const char *gid = jstr(&a, a.arr_elems[garsv->u.off + g], NULL);
                if (gid && *gid) {
                    copy_cstr(ch->garrison_ids[ch->garrison_count++], sizeof(ch->garrison_ids[0]), gid);
                }
            }
        }

        ht_insert(ds->ht_chess, SH_DATA_HT_CHESS, ch->chess_id, idx);
    }

    json_arena_free(&a);
    return true;
}

static bool load_bonds(const char *dir, ShDataStore *ds) {
    ShJsonArena a;
    uint32_t root = UINT32_MAX;
    if (!load_json_file(dir, "bonds.json", &a, &root)) return false;

    const ShJsonVal *rv = jval(&a, root);
    if (!rv || rv->type != SHJ_OBJ) { json_arena_free(&a); return false; }

    const ShJsonPair *pairs = a.obj_pairs + rv->u.off;
    for (uint32_t i = 0; i < rv->len && ds->bond_count < SH_DATA_MAX_BONDS; i++) {
        uint32_t bval = pairs[i].val_idx;
        const ShJsonVal *bv = jval(&a, bval);
        if (!bv || bv->type != SHJ_OBJ) continue;

        int32_t idx = ds->bond_count++;
        ShBondDef *bd = &ds->bonds[idx];
        memset(bd, 0, sizeof(*bd));

        const char *bid = jstr(&a, jobj_get(&a, bval, "bondId"), a.str_buf + pairs[i].key_off);
        copy_cstr(bd->bond_id, sizeof(bd->bond_id), bid);
        copy_cstr(bd->name, sizeof(bd->name), jstr(&a, jobj_get(&a, bval, "name"), bid));
        bd->is_core = jbool(&a, jobj_get(&a, bval, "isCore"), false);
        bd->active_count = jint(&a, jobj_get(&a, bval, "activeCount"), 0);
        bd->weight = jint(&a, jobj_get(&a, bval, "weight"), 0);
        bd->counts_hand = jbool(&a, jobj_get(&a, bval, "countsHand"), false);
        bd->counts_golden_only = jbool(&a, jobj_get(&a, bval, "countsGoldenOnly"), false);

        uint32_t th_idx = jobj_get(&a, bval, "thresholds");
        const ShJsonVal *thv = jval(&a, th_idx);
        if (thv && thv->type == SHJ_ARR) {
            for (uint32_t t = 0; t < thv->len && bd->threshold_count < SH_DATA_MAX_BOND_THRESHOLDS; t++) {
                bd->thresholds[bd->threshold_count++] = jint(&a, a.arr_elems[thv->u.off + t], 0);
            }
        }

        ht_insert(ds->ht_bonds, SH_DATA_HT_BONDS, bd->bond_id, idx);
    }

    json_arena_free(&a);
    return true;
}

static bool load_items(const char *dir, ShDataStore *ds) {
    ShJsonArena a;
    uint32_t root = UINT32_MAX;
    if (!load_json_file(dir, "items.json", &a, &root)) return false;

    const ShJsonVal *rv = jval(&a, root);
    if (!rv || rv->type != SHJ_OBJ) { json_arena_free(&a); return false; }

    const ShJsonPair *pairs = a.obj_pairs + rv->u.off;
    for (uint32_t i = 0; i < rv->len && ds->item_count < SH_DATA_MAX_ITEMS; i++) {
        uint32_t ival = pairs[i].val_idx;
        const ShJsonVal *iv = jval(&a, ival);
        if (!iv || iv->type != SHJ_OBJ) continue;

        int32_t idx = ds->item_count++;
        ShItemDef *it = &ds->items[idx];
        memset(it, 0, sizeof(*it));

        const char *id = jstr(&a, jobj_get(&a, ival, "id"), a.str_buf + pairs[i].key_off);
        copy_cstr(it->id, sizeof(it->id), id);
        copy_cstr(it->base_id, sizeof(it->base_id), jstr(&a, jobj_get(&a, ival, "baseId"), id));
        copy_cstr(it->golden_id, sizeof(it->golden_id), jstr(&a, jobj_get(&a, ival, "goldenId"), ""));
        copy_cstr(it->name, sizeof(it->name), jstr(&a, jobj_get(&a, ival, "name"), id));
        it->tier = jint(&a, jobj_get(&a, ival, "tier"), 1);
        it->price = jint(&a, jobj_get(&a, ival, "price"), 0);
        it->is_golden = jbool(&a, jobj_get(&a, ival, "isGolden"), false);
        it->hide_in_shop = jbool(&a, jobj_get(&a, ival, "hideInShop"), false);
        it->mergeable = jbool(&a, jobj_get(&a, ival, "mergeable"), false);
        copy_cstr(it->give_bond_id, sizeof(it->give_bond_id), jstr(&a, jobj_get(&a, ival, "giveBondId"), ""));
        copy_cstr(it->effect_id, sizeof(it->effect_id), jstr(&a, jobj_get(&a, ival, "effectId"), ""));

        parse_bb_object(&a, jobj_get(&a, ival, "params"), it->bb, &it->bb_count);
        uint32_t buffs_idx = jobj_get(&a, ival, "buffs");
        const ShJsonVal *bfv = jval(&a, buffs_idx);
        if (bfv && bfv->type == SHJ_ARR) {
            for (uint32_t k = 0; k < bfv->len; k++) {
                uint32_t bel = a.arr_elems[bfv->u.off + k];
                parse_bb_object(&a, jobj_get(&a, bel, "bb"), it->bb, &it->bb_count);
            }
        }

        ht_insert(ds->ht_items, SH_DATA_HT_ITEMS, it->id, idx);
    }

    json_arena_free(&a);
    return true;
}

static bool load_bands(const char *dir, ShDataStore *ds) {
    ShJsonArena a;
    uint32_t root = UINT32_MAX;
    if (!load_json_file(dir, "bands.json", &a, &root)) return false;

    const ShJsonVal *rv = jval(&a, root);
    if (!rv || rv->type != SHJ_OBJ) { json_arena_free(&a); return false; }

    const ShJsonPair *pairs = a.obj_pairs + rv->u.off;
    for (uint32_t i = 0; i < rv->len && ds->band_count < SH_DATA_MAX_BANDS; i++) {
        uint32_t bval = pairs[i].val_idx;
        const ShJsonVal *bv = jval(&a, bval);
        if (!bv || bv->type != SHJ_OBJ) continue;

        int32_t idx = ds->band_count++;
        ShBandDef *bd = &ds->bands[idx];
        memset(bd, 0, sizeof(*bd));

        const char *bid = jstr(&a, jobj_get(&a, bval, "bandId"), a.str_buf + pairs[i].key_off);
        copy_cstr(bd->band_id, sizeof(bd->band_id), bid);
        copy_cstr(bd->name, sizeof(bd->name), jstr(&a, jobj_get(&a, bval, "name"), bid));
        bd->total_hp = jint(&a, jobj_get(&a, bval, "totalHp"), ds->config.default_start_lp);
        copy_cstr(bd->effect_id, sizeof(bd->effect_id), jstr(&a, jobj_get(&a, bval, "effectId"), ""));

        parse_bb_object(&a, jobj_get(&a, bval, "params"), bd->bb, &bd->bb_count);
        uint32_t buffs_idx = jobj_get(&a, bval, "buffs");
        const ShJsonVal *bfv = jval(&a, buffs_idx);
        if (bfv && bfv->type == SHJ_ARR && bfv->len > 0) {
            uint32_t b0 = a.arr_elems[bfv->u.off];
            uint32_t bbstr = jobj_get(&a, b0, "bbStr");
            const char *bkey = (bbstr != UINT32_MAX) ? jstr(&a, jobj_get(&a, bbstr, "key"), NULL) : NULL;
            if (!bkey) bkey = jstr(&a, jobj_get(&a, b0, "key"), "");
            copy_cstr(bd->buff_key, sizeof(bd->buff_key), bkey);
            for (uint32_t k = 0; k < bfv->len; k++) {
                uint32_t bel = a.arr_elems[bfv->u.off + k];
                parse_bb_object(&a, jobj_get(&a, bel, "bb"), bd->bb, &bd->bb_count);
            }
        }

        ht_insert(ds->ht_bands, SH_DATA_HT_BANDS, bd->band_id, idx);
    }

    json_arena_free(&a);
    return true;
}

static bool load_bosses(const char *dir, ShDataStore *ds) {
    ShJsonArena a;
    uint32_t root = UINT32_MAX;
    if (!load_json_file(dir, "bosses.json", &a, &root)) return false;

    const ShJsonVal *rv = jval(&a, root);
    if (!rv || rv->type != SHJ_OBJ) { json_arena_free(&a); return false; }

    const ShJsonPair *pairs = a.obj_pairs + rv->u.off;
    for (uint32_t i = 0; i < rv->len && ds->boss_count < SH_DATA_MAX_BOSSES; i++) {
        uint32_t bval = pairs[i].val_idx;
        const ShJsonVal *bv = jval(&a, bval);
        if (!bv || bv->type != SHJ_OBJ) continue;

        int32_t idx = ds->boss_count++;
        ShBossDef *bs = &ds->bosses[idx];
        memset(bs, 0, sizeof(*bs));

        const char *bid = jstr(&a, jobj_get(&a, bval, "bossId"), a.str_buf + pairs[i].key_off);
        copy_cstr(bs->boss_id, sizeof(bs->boss_id), bid);
        copy_cstr(bs->enemy_key, sizeof(bs->enemy_key), jstr(&a, jobj_get(&a, bval, "enemyKey"), ""));
        bs->enemy_idx = sh_data_find_enemy(ds, bs->enemy_key);
        copy_cstr(bs->name, sizeof(bs->name), jstr(&a, jobj_get(&a, bval, "name"), bid));
        bs->weight = jint(&a, jobj_get(&a, bval, "weight"), 0);
        bs->hidden = jbool(&a, jobj_get(&a, bval, "hidden"), false);
        bs->lpr = jint(&a, jobj_get(&a, bval, "lpr"), 2);

        uint32_t bp = jobj_get(&a, bval, "bloodPoint");
        if (bp != UINT32_MAX && jval(&a, bp)->type == SHJ_OBJ) {
            bs->blood_point[SH_DIFF_FUNNY]  = jnum(&a, jobj_get(&a, bp, "FUNNY"), 0.0);
            bs->blood_point[SH_DIFF_NORMAL] = jnum(&a, jobj_get(&a, bp, "NORMAL"), 0.0);
            bs->blood_point[SH_DIFF_HARD]   = jnum(&a, jobj_get(&a, bp, "HARD"), 0.0);
            bs->blood_point[SH_DIFF_ABYSS]  = jnum(&a, jobj_get(&a, bp, "ABYSS"), 0.0);
        }

        ht_insert(ds->ht_bosses, SH_DATA_HT_BOSSES, bs->boss_id, idx);
    }

    json_arena_free(&a);
    return true;
}

static bool load_tokens(const char *dir, ShDataStore *ds) {
    ShJsonArena a;
    uint32_t root = UINT32_MAX;
    if (!load_json_file(dir, "tokens.json", &a, &root)) return false;

    const ShJsonVal *rv = jval(&a, root);
    if (!rv || rv->type != SHJ_OBJ) { json_arena_free(&a); return false; }

    const ShJsonPair *pairs = a.obj_pairs + rv->u.off;
    for (uint32_t i = 0; i < rv->len && ds->token_count < SH_DATA_MAX_TOKENS; i++) {
        uint32_t tval = pairs[i].val_idx;
        const ShJsonVal *tv = jval(&a, tval);
        if (!tv || tv->type != SHJ_OBJ) continue;

        int32_t idx = ds->token_count++;
        ShTokenDef *tk = &ds->tokens[idx];
        memset(tk, 0, sizeof(*tk));

        const char *tid = jstr(&a, jobj_get(&a, tval, "tokenId"), a.str_buf + pairs[i].key_off);
        copy_cstr(tk->token_id, sizeof(tk->token_id), tid);
        copy_cstr(tk->name, sizeof(tk->name), jstr(&a, jobj_get(&a, tval, "name"), tid));
        tk->placeable = jbool(&a, jobj_get(&a, tval, "placeable"), false);
        tk->owner_range = jbool(&a, jobj_get(&a, tval, "ownerRange"), false);

        uint32_t st_idx = jobj_get(&a, tval, "stats");
        double max_hp = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "maxHp"), 1000.0) : 1000.0;
        if (max_hp < 1.0) max_hp = 1.0;
        double aspd = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "aspd"), 100.0) : 100.0;
        if (aspd == 0.0) aspd = 100.0;
        double bat = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "bat"), 1.0) : 1.0;
        if (bat < 0.05) bat = 0.05;

        tk->base.max_hp = max_hp;
        tk->base.atk = (st_idx != UINT32_MAX) ? fmax(0.0, jnum(&a, jobj_get(&a, st_idx, "atk"), 0.0)) : 0.0;
        tk->base.def = (st_idx != UINT32_MAX) ? fmax(0.0, jnum(&a, jobj_get(&a, st_idx, "def"), 0.0)) : 0.0;
        tk->base.res = (st_idx != UINT32_MAX) ? fmax(0.0, jnum(&a, jobj_get(&a, st_idx, "res"), 0.0)) : 0.0;
        tk->base.aspd = aspd;
        tk->base.bat = bat;
        tk->base.block_cnt = (st_idx != UINT32_MAX) ? fmax(0.0, jnum(&a, jobj_get(&a, st_idx, "blockCnt"), 0.0)) : 0.0;
        tk->base.cost = (st_idx != UINT32_MAX) ? fmax(0.0, jnum(&a, jobj_get(&a, st_idx, "cost"), 5.0)) : 5.0;
        tk->base.respawn_time = (st_idx != UINT32_MAX) ? fmax(0.0, jnum(&a, jobj_get(&a, st_idx, "respawnTime"), 5.0)) : 5.0;
        tk->base.sp_recovery = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "spRecovery"), 1.0) : 1.0;
        tk->base.hp_recovery_per_sec = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "hpRecoveryPerSec"), 0.0) : 0.0;
        tk->base.move_speed = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "moveSpeed"), 1.0) : 1.0;
        tk->base.taunt_level = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "tauntLevel"), 0.0) : 0.0;
        tk->base.mass_level = (st_idx != UINT32_MAX) ? jnum(&a, jobj_get(&a, st_idx, "massLevel"), 0.0) : 0.0;

        tk->rel_range_count = parse_range_grid(&a, jobj_get(&a, tval, "rangeGrid"),
                                               tk->rel_range_rc, SH_MAX_RANGE_CELLS);
        if (tk->rel_range_count == 0) {
            tk->rel_range_rc[0] = 0; tk->rel_range_rc[1] = 0;
            tk->rel_range_rc[2] = 0; tk->rel_range_rc[3] = 1;
            tk->rel_range_count = 2;
        }

        uint32_t chf_idx = jobj_get(&a, tval, "canHitFly");
        const ShJsonVal *chfv = jval(&a, chf_idx);
        bool has_chf = (chfv && chfv->type == SHJ_BOOL);
        resolve_chess_profile(jstr(&a, jobj_get(&a, tval, "profession"), "TOKEN"),
                              jstr(&a, jobj_get(&a, tval, "subProfessionId"), NULL),
                              jstr(&a, jobj_get(&a, tval, "dmgType"), NULL),
                              jstr(&a, jobj_get(&a, tval, "attackKind"), NULL),
                              jstr(&a, jobj_get(&a, tval, "projectile"), NULL),
                              has_chf, has_chf ? (chfv->bval != 0) : false,
                              NULL, 0.0, true, tk->base.atk, &tk->profile);

        ht_insert(ds->ht_tokens, SH_DATA_HT_TOKENS, tk->token_id, idx);
    }

    json_arena_free(&a);
    return true;
}

static bool load_garrisons(const char *dir, ShDataStore *ds) {
    ShJsonArena a;
    uint32_t root = UINT32_MAX;
    if (!load_json_file(dir, "garrisons.json", &a, &root)) return false;

    const ShJsonVal *rv = jval(&a, root);
    if (!rv || rv->type != SHJ_OBJ) { json_arena_free(&a); return false; }

    const ShJsonPair *pairs = a.obj_pairs + rv->u.off;
    for (uint32_t i = 0; i < rv->len && ds->garrison_count < SH_DATA_MAX_GARRISONS; i++) {
        uint32_t gval = pairs[i].val_idx;
        const ShJsonVal *gv = jval(&a, gval);
        if (!gv || gv->type != SHJ_OBJ) continue;

        int32_t idx = ds->garrison_count++;
        ShGarrisonDef *gd = &ds->garrisons[idx];
        memset(gd, 0, sizeof(*gd));

        const char *gid = jstr(&a, jobj_get(&a, gval, "garrisonId"), a.str_buf + pairs[i].key_off);
        copy_cstr(gd->garrison_id, sizeof(gd->garrison_id), gid);
        copy_cstr(gd->effect_key, sizeof(gd->effect_key), jstr(&a, jobj_get(&a, gval, "effectKey"), ""));
        copy_cstr(gd->event_type, sizeof(gd->event_type), jstr(&a, jobj_get(&a, gval, "eventType"), ""));
        parse_bb_object(&a, jobj_get(&a, gval, "bb"), gd->bb, &gd->bb_count);

        ht_insert(ds->ht_garrisons, SH_DATA_HT_GARRISONS, gd->garrison_id, idx);
    }

    json_arena_free(&a);
    return true;
}

static void load_choices_meta(const char *dir, ShDataStore *ds) {
    ShJsonArena a;
    uint32_t root = UINT32_MAX;
    if (!load_json_file(dir, "choices.json", &a, &root)) return;

    uint32_t ev = jobj_get(&a, root, "events");
    const ShJsonVal *evv = jval(&a, ev);
    if (evv && evv->type == SHJ_OBJ) {
        ds->config.choice_event_count = (int32_t)evv->len;
    }
    json_arena_free(&a);
}

/* =========================================================================
 * Public API Implementation
 * ========================================================================= */

ShDataStore *sh_data_load_dir(const char *data_dir) {
    if (!data_dir || !*data_dir) return NULL;

    ShDataStore *ds = (ShDataStore *)calloc(1, sizeof(ShDataStore));
    if (!ds) return NULL;

    ht_clear(ds->ht_stages, SH_DATA_HT_STAGES);
    ht_clear(ds->ht_enemies, SH_DATA_HT_ENEMIES);
    ht_clear(ds->ht_waves, SH_DATA_HT_WAVES);
    ht_clear(ds->ht_chess, SH_DATA_HT_CHESS);
    ht_clear(ds->ht_bonds, SH_DATA_HT_BONDS);
    ht_clear(ds->ht_items, SH_DATA_HT_ITEMS);
    ht_clear(ds->ht_bands, SH_DATA_HT_BANDS);
    ht_clear(ds->ht_bosses, SH_DATA_HT_BOSSES);
    ht_clear(ds->ht_tokens, SH_DATA_HT_TOKENS);
    ht_clear(ds->ht_garrisons, SH_DATA_HT_GARRISONS);

    PoolOverride pool_ov[128];
    int32_t pool_ov_count = 0;

    /* Load config first for defaults and poolCopies overrides */
    load_config(data_dir, ds, pool_ov, &pool_ov_count, 128);

    /* Load core datasets (enemies before waves & bosses for enemy_idx resolution) */
    bool ok = true;
    ok = ok && load_stages(data_dir, ds);
    ok = ok && load_enemies(data_dir, ds);
    ok = ok && load_waves(data_dir, ds);
    ok = ok && load_chess(data_dir, ds, pool_ov, pool_ov_count);
    ok = ok && load_bonds(data_dir, ds);
    ok = ok && load_items(data_dir, ds);
    ok = ok && load_bands(data_dir, ds);
    ok = ok && load_bosses(data_dir, ds);
    ok = ok && load_tokens(data_dir, ds);
    ok = ok && load_garrisons(data_dir, ds);

    if (!ok) {
        sh_data_destroy(ds);
        return NULL;
    }

    load_choices_meta(data_dir, ds);
    return ds;
}

void sh_data_destroy(ShDataStore *ds) {
    if (!ds) return;
    for (int32_t i = 0; i < ds->stage_count; i++) {
        sh_grid_free(&ds->stages[i].grid);
    }
    free(ds);
}

/* O(1) FNV-1a lookups */
#define SH_DATA_FIND_IMPL(fn_name, ht_field, ht_cap, arr_field, key_field) \
int32_t fn_name(const ShDataStore *ds, const char *key) { \
    if (!ds || !key || !*key) return -1; \
    uint32_t mask = (uint32_t)((ht_cap) - 1); \
    uint32_t slot = fnv1a_str(key) & mask; \
    for (int32_t probe = 0; probe < (ht_cap); probe++) { \
        int16_t idx = ds->ht_field[(slot + (uint32_t)probe) & mask]; \
        if (idx < 0) return -1; \
        if (strcmp(ds->arr_field[idx].key_field, key) == 0) return (int32_t)idx; \
    } \
    return -1; \
}

SH_DATA_FIND_IMPL(sh_data_find_stage,    ht_stages,    SH_DATA_HT_STAGES,    stages,    id)
SH_DATA_FIND_IMPL(sh_data_find_wave,     ht_waves,     SH_DATA_HT_WAVES,     waves,     id)
SH_DATA_FIND_IMPL(sh_data_find_enemy,    ht_enemies,   SH_DATA_HT_ENEMIES,   enemies,   key)
SH_DATA_FIND_IMPL(sh_data_find_chess,    ht_chess,     SH_DATA_HT_CHESS,     chess,     chess_id)
SH_DATA_FIND_IMPL(sh_data_find_bond,     ht_bonds,     SH_DATA_HT_BONDS,     bonds,     bond_id)
SH_DATA_FIND_IMPL(sh_data_find_item,     ht_items,     SH_DATA_HT_ITEMS,     items,     id)
SH_DATA_FIND_IMPL(sh_data_find_band,     ht_bands,     SH_DATA_HT_BANDS,     bands,     band_id)
SH_DATA_FIND_IMPL(sh_data_find_boss,     ht_bosses,    SH_DATA_HT_BOSSES,    bosses,    boss_id)
SH_DATA_FIND_IMPL(sh_data_find_token,    ht_tokens,    SH_DATA_HT_TOKENS,    tokens,    token_id)
SH_DATA_FIND_IMPL(sh_data_find_garrison, ht_garrisons, SH_DATA_HT_GARRISONS, garrisons, garrison_id)

double sh_data_bb_get(const ShBbEntry *bb, int32_t count, const char *key, double def_val) {
    if (!bb || count <= 0 || !key) return def_val;
    for (int32_t i = 0; i < count; i++) {
        if (strcmp(bb[i].key, key) == 0) return bb[i].val;
    }
    return def_val;
}

/* =========================================================================
 * Wave-to-Battle Builder & Chess-to-Battle Spawner
 * ========================================================================= */

static void compile_wave_route(const ShWaveRoute *rt, ShRouteSpec *out) {
    memset(out, 0, sizeof(*out));
    out->allow_diagonal = false;
    if (!rt) return;

    int32_t max_ckpts = SH_MAX_ROUTE_LEGS - 1; /* reserve last slot for final end MOVE */
    int32_t cnt = rt->checkpoint_count < max_ckpts ? rt->checkpoint_count : max_ckpts;
    for (int32_t i = 0; i < cnt; i++) {
        ShRouteLeg *leg = &out->legs[out->leg_count++];
        leg->type = rt->checkpoints[i].type;
        leg->r = rt->checkpoints[i].r;
        leg->c = rt->checkpoints[i].c;
        leg->wait_time = rt->checkpoints[i].wait_time;
    }
    /* Append final destination MOVE leg */
    ShRouteLeg *fin = &out->legs[out->leg_count++];
    fin->type = SH_LEG_MOVE;
    fin->r = rt->end_r;
    fin->c = rt->end_c;
    fin->wait_time = 0.0;
}

ShWaveTemplate *sh_data_build_wave_template(const ShDataStore *ds, int32_t wave_idx,
                                            int32_t player_idx, double hp_mul, double atk_mul) {
    if (!ds || wave_idx < 0 || wave_idx >= ds->wave_count) return NULL;
    if (!isfinite(hp_mul) || hp_mul <= 0.0) hp_mul = 1.0;
    if (!isfinite(atk_mul) || atk_mul < 0.0) atk_mul = 1.0;

    const ShWaveDef *wd = &ds->waves[wave_idx];
    ShSpawnEntry *entries = (ShSpawnEntry *)calloc(SH_MAX_SPAWNS, sizeof(ShSpawnEntry));
    if (!entries) return NULL;

    int32_t n = 0;
    for (int32_t i = 0; i < wd->spawn_count && n < SH_MAX_SPAWNS; i++) {
        const ShWaveSpawn *sp = &wd->spawns[i];
        const ShEnemyDef *ed = (sp->enemy_idx >= 0 && sp->enemy_idx < ds->enemy_count)
                                   ? &ds->enemies[sp->enemy_idx]
                                   : NULL;
        const ShWaveRoute *rt = NULL;
        if (wd->route_count > 0) {
            int32_t ridx = (sp->route_idx >= 0 && sp->route_idx < wd->route_count) ? sp->route_idx : 0;
            rt = &wd->routes[ridx];
        }

        int32_t count = sp->count > 0 ? sp->count : 1;
        double interval = sp->interval > 0.0 ? sp->interval : 0.0;
        bool is_tag_boss = (strcmp(sp->tag, "boss") == 0);
        bool is_tag_part = (strcmp(sp->tag, "part") == 0);

        for (int32_t c = 0; c < count && n < SH_MAX_SPAWNS; c++) {
            ShSpawnEntry *se = &entries[n++];
            memset(se, 0, sizeof(*se));
            se->time = sp->time + (double)c * interval;
            se->player_idx = player_idx;
            se->def_id = sp->enemy_idx;
            se->x = rt ? (double)rt->start_c : 0.0;
            se->y = rt ? (double)rt->start_r : 0.0;

            if (ed) {
                se->motion = ed->motion;
                se->is_boss = (ed->rank == SH_RANK_BOSS) || is_tag_boss;
                se->precounted = !ed->not_count_in_total && !is_tag_boss && !is_tag_part;
                se->block_weight = ed->block_weight;
                se->lpr = ed->lpr;
                se->base = ed->base;
                se->base.max_hp = fmax(1.0, se->base.max_hp * hp_mul);
                se->base.atk = fmax(0.0, se->base.atk * atk_mul);
                se->profile = ed->profile;
                se->hit_area = ed->hit_area;
            } else {
                se->motion = rt ? rt->motion : SH_MOTION_GROUND;
                se->is_boss = is_tag_boss;
                se->precounted = !is_tag_boss && !is_tag_part;
                se->block_weight = 1;
                se->lpr = 1;
                se->base.max_hp = fmax(1.0, 1000.0 * hp_mul);
                se->base.atk = fmax(0.0, 200.0 * atk_mul);
                se->base.aspd = 100.0;
                se->base.bat = 2.0;
                se->base.move_speed = 1.0;
                se->base.mass_level = 1.0;
                se->profile.dmg_type = SH_DMG_PHYS;
                se->profile.max_targets = 1;
                se->profile.multi_hit = 1;
                se->profile.dmg_mul = 1.0;
                se->profile.splash_mul = 1.0;
                se->profile.elem_id = -1;
            }

            compile_wave_route(rt, &se->route);
        }
    }

    ShWaveTemplate *wt = sh_wave_template_create(entries, n);
    free(entries);
    return wt;
}

int32_t sh_data_add_chess_ally(const ShDataStore *ds, ShBattle *b, int32_t player_idx,
                               int32_t chess_idx, int32_t board_r, int32_t board_c, ShDir dir) {
    if (!ds || !b || chess_idx < 0 || chess_idx >= ds->chess_count) return -1;
    const ShChessDef *ch = &ds->chess[chess_idx];
    int32_t slot = sh_battle_add_ally(b, player_idx, SH_KIND_OP,
                                      board_r, board_c, dir, ch->position_ground,
                                      &ch->base, &ch->profile, &ch->skill,
                                      ch->rel_range_rc, ch->rel_range_count);
    if (slot >= 0 && slot < b->unit_count) {
        b->units[slot].def_id = chess_idx;
    }
    return slot;
}
