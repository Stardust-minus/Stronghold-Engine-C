/* src/core/match_rules_ext.c — Pure-C23 Complete Match Gameplay Rules Engine
 *
 * Zero-dependency implementation of:
 *   1. Real SP_DRAFT (机变) system + browser-exact m.public.sp JSON emitter
 *   2. All 40 official Bands (策略) prep & active command runtime
 *   3. All 115 Items prep/equip/consumable/art/emblem effects & progress counters
 *   4. All 249 Garrisons (驻守/特质) prep triggers & Add-on Bond meta
 *   5. 联防 (ShUniteField) dual-player shared field & 隐藏 Boss (ShHiddenCore) + HMAC Secret
 *   6. 自选 DIY (ShDiyLoadout) & 补位 (ShStandInResolver)
 */

#define _POSIX_C_SOURCE 200809L

#include "stronghold/sh_match_rules.h"
#include "stronghold/sh_cluster.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Internal String & Blackboard Helpers
 * ========================================================================= */

static void mr_copy_str(char *dst, size_t dst_sz, const char *src, size_t src_len) {
    if (!dst || dst_sz == 0) return;
    if (!src || src_len == 0) {
        dst[0] = '\0';
        return;
    }
    size_t n = src_len < (dst_sz - 1) ? src_len : (dst_sz - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void mr_copy_cstr(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    mr_copy_str(dst, dst_sz, src, strlen(src));
}

static bool mr_ends_with(const char *s, const char *suffix) {
    if (!s || !suffix) return false;
    size_t sl = strlen(s), xl = strlen(suffix);
    return sl >= xl && memcmp(s + sl - xl, suffix, xl) == 0;
}

static bool mr_starts_with(const char *s, const char *prefix) {
    if (!s || !prefix) return false;
    size_t pl = strlen(prefix);
    return strncmp(s, prefix, pl) == 0;
}

static void mr_item_key_of(const char *id, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!id) {
        out[0] = '\0';
        return;
    }
    size_t n = strlen(id);
    if (n >= 2 && id[n - 2] == '_' && (id[n - 1] == 'a' || id[n - 1] == 'b')) {
        n -= 2;
    }
    mr_copy_str(out, cap, id, n);
}

static double mr_bb_num(const ShRuleBbNum *bb, int32_t count, const char *key, double def_val) {
    if (!bb || !key) return def_val;
    for (int32_t i = 0; i < count; i++) {
        if (strcmp(bb[i].key, key) == 0) return bb[i].val;
    }
    return def_val;
}

static bool mr_bb_has_num(const ShRuleBbNum *bb, int32_t count, const char *key) {
    if (!bb || !key) return false;
    for (int32_t i = 0; i < count; i++) {
        if (strcmp(bb[i].key, key) == 0) return true;
    }
    return false;
}

static const char *mr_bb_str(const ShRuleBbStr *bb, int32_t count, const char *key, const char *def_val) {
    if (!bb || !key) return def_val;
    for (int32_t i = 0; i < count; i++) {
        if (strcmp(bb[i].key, key) == 0) return bb[i].val;
    }
    return def_val;
}

static void mr_bb_add_num(ShRuleBbNum *bb, int32_t *count, const char *key, double val) {
    if (!bb || !count || !key || *count >= SH_RULES_MAX_BB) return;
    mr_copy_cstr(bb[*count].key, sizeof(bb[*count].key), key);
    bb[*count].val = val;
    (*count)++;
}

static void mr_bb_add_str(ShRuleBbStr *bb, int32_t *count, const char *key, const char *val) {
    if (!bb || !count || !key || !val || *count >= SH_RULES_MAX_BB) return;
    mr_copy_cstr(bb[*count].key, sizeof(bb[*count].key), key);
    mr_copy_cstr(bb[*count].val, sizeof(bb[*count].val), val);
    (*count)++;
}

static int32_t mr_split_csv(const char *csv, char out[][64], int32_t max_out) {
    if (!csv || !*csv || max_out <= 0) return 0;
    int32_t n = 0;
    const char *p = csv;
    while (*p && n < max_out) {
        while (*p && (*p == ',' || isspace((unsigned char)*p))) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ',') p++;
        const char *end = p;
        while (end > start && isspace((unsigned char)end[-1])) end--;
        if (end > start) {
            mr_copy_str(out[n], 64, start, (size_t)(end - start));
            n++;
        }
        if (*p == ',') p++;
    }
    return n;
}

static int32_t mr_weighted_pick(ShRng *rng, const double *weights, int32_t count) {
    if (!rng || !weights || count <= 0) return -1;
    double total = 0.0;
    for (int32_t i = 0; i < count; i++) {
        if (weights[i] > 0.0 && isfinite(weights[i])) total += weights[i];
    }
    if (!(total > 0.0)) return -1;
    double r = sh_rng_next(rng) * total;
    int32_t last_pos = -1;
    for (int32_t i = 0; i < count; i++) {
        if (weights[i] > 0.0 && isfinite(weights[i])) {
            last_pos = i;
            r -= weights[i];
            if (r < 0.0) return i;
        }
    }
    return last_pos;
}

static int32_t mr_layer_gain_room(int32_t current, int32_t add, bool cap_off) {
    if (add <= 0) return 0;
    if (cap_off) return add;
    if (current >= SH_BOND_LAYER_CAP) return 0;
    int32_t room = SH_BOND_LAYER_CAP - current;
    return add < room ? add : room;
}

static bool mr_require_active_desc(const char *desc) {
    if (!desc || !*desc) return false;
    if (strstr(desc, "\xE6\x97\xA0\xE9\x9C\x80\xE6\xBF\x80\xE6\xB4\xBB") != NULL) return false; /* 无需激活 */
    if (strstr(desc, "\xE5\xB7\xB2\xE6\xBF\x80\xE6\xB4\xBB") != NULL) return true;  /* 已激活 */
    if (strstr(desc, "\xE6\xBF\x80\xE6\xB4\xBB\xE4\xB8\x94") != NULL) return true;  /* 激活且 */
    return false;
}

/* =========================================================================
 * Zero-Dependency Arena JSON Parser (for official SP_DATA_DIR loading)
 * ========================================================================= */

typedef enum MrJType {
    MRJ_NULL = 0,
    MRJ_BOOL = 1,
    MRJ_NUM  = 2,
    MRJ_STR  = 3,
    MRJ_ARR  = 4,
    MRJ_OBJ  = 5
} MrJType;

typedef struct MrJVal {
    uint8_t  type;
    uint8_t  bval;
    uint16_t _pad;
    uint32_t len;
    union {
        double   num;
        uint32_t off;
    } u;
} MrJVal;

typedef struct MrJPair {
    uint32_t key_off;
    uint32_t key_len;
    uint32_t val_idx;
} MrJPair;

typedef struct MrJArena {
    MrJVal   *vals;
    uint32_t  val_cnt, val_cap;
    char     *strs;
    uint32_t  str_cnt, str_cap;
    uint32_t *elems;
    uint32_t  elem_cnt, elem_cap;
    MrJPair  *pairs;
    uint32_t  pair_cnt, pair_cap;
} MrJArena;

static void mrj_free(MrJArena *a) {
    if (!a) return;
    free(a->vals);
    free(a->strs);
    free(a->elems);
    free(a->pairs);
    memset(a, 0, sizeof(*a));
}

static bool mrj_grow_vals(MrJArena *a, uint32_t need) {
    if (a->val_cnt + need <= a->val_cap) return true;
    uint32_t ncap = a->val_cap ? a->val_cap * 2u : 1024u;
    while (ncap < a->val_cnt + need) ncap *= 2u;
    MrJVal *p = (MrJVal *)realloc(a->vals, (size_t)ncap * sizeof(MrJVal));
    if (!p) return false;
    a->vals = p;
    a->val_cap = ncap;
    return true;
}

static bool mrj_grow_strs(MrJArena *a, uint32_t need) {
    if (a->str_cnt + need <= a->str_cap) return true;
    uint32_t ncap = a->str_cap ? a->str_cap * 2u : 16384u;
    while (ncap < a->str_cnt + need) ncap *= 2u;
    char *p = (char *)realloc(a->strs, (size_t)ncap);
    if (!p) return false;
    a->strs = p;
    a->str_cap = ncap;
    return true;
}

static bool mrj_grow_elems(MrJArena *a, uint32_t need) {
    if (a->elem_cnt + need <= a->elem_cap) return true;
    uint32_t ncap = a->elem_cap ? a->elem_cap * 2u : 1024u;
    while (ncap < a->elem_cnt + need) ncap *= 2u;
    uint32_t *p = (uint32_t *)realloc(a->elems, (size_t)ncap * sizeof(uint32_t));
    if (!p) return false;
    a->elems = p;
    a->elem_cap = ncap;
    return true;
}

static bool mrj_grow_pairs(MrJArena *a, uint32_t need) {
    if (a->pair_cnt + need <= a->pair_cap) return true;
    uint32_t ncap = a->pair_cap ? a->pair_cap * 2u : 1024u;
    while (ncap < a->pair_cnt + need) ncap *= 2u;
    MrJPair *p = (MrJPair *)realloc(a->pairs, (size_t)ncap * sizeof(MrJPair));
    if (!p) return false;
    a->pairs = p;
    a->pair_cap = ncap;
    return true;
}

typedef struct MrJParser {
    const char *src;
    size_t      len;
    size_t      pos;
    MrJArena   *a;
    int32_t     depth;
    bool        err;
} MrJParser;

static void mrj_ws(MrJParser *p) {
    while (p->pos < p->len) {
        char c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') p->pos++;
        else break;
    }
}

static int mrj_hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool mrj_push_utf8(MrJArena *a, uint32_t cp) {
    if (!mrj_grow_strs(a, 5)) return false;
    if (cp < 0x80u) {
        a->strs[a->str_cnt++] = (char)cp;
    } else if (cp < 0x800u) {
        a->strs[a->str_cnt++] = (char)(0xC0u | (cp >> 6));
        a->strs[a->str_cnt++] = (char)(0x80u | (cp & 0x3Fu));
    } else if (cp < 0x10000u) {
        a->strs[a->str_cnt++] = (char)(0xE0u | (cp >> 12));
        a->strs[a->str_cnt++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        a->strs[a->str_cnt++] = (char)(0x80u | (cp & 0x3Fu));
    } else {
        a->strs[a->str_cnt++] = (char)(0xF0u | (cp >> 18));
        a->strs[a->str_cnt++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        a->strs[a->str_cnt++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        a->strs[a->str_cnt++] = (char)(0x80u | (cp & 0x3Fu));
    }
    return true;
}

static bool mrj_parse_str_raw(MrJParser *p, uint32_t *out_off, uint32_t *out_len) {
    if (p->pos >= p->len || p->src[p->pos] != '"') {
        p->err = true;
        return false;
    }
    p->pos++;
    uint32_t start = p->a->str_cnt;
    while (p->pos < p->len) {
        char c = p->src[p->pos++];
        if (c == '"') {
            if (!mrj_grow_strs(p->a, 1)) {
                p->err = true;
                return false;
            }
            uint32_t slen = p->a->str_cnt - start;
            p->a->strs[p->a->str_cnt++] = '\0';
            *out_off = start;
            *out_len = slen;
            return true;
        }
        if (c == '\\') {
            if (p->pos >= p->len) {
                p->err = true;
                return false;
            }
            char e = p->src[p->pos++];
            if (e == 'u') {
                if (p->pos + 4 > p->len) {
                    p->err = true;
                    return false;
                }
                int h0 = mrj_hex(p->src[p->pos]), h1 = mrj_hex(p->src[p->pos + 1]);
                int h2 = mrj_hex(p->src[p->pos + 2]), h3 = mrj_hex(p->src[p->pos + 3]);
                if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) {
                    p->err = true;
                    return false;
                }
                p->pos += 4;
                uint32_t cp = (uint32_t)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                if (cp >= 0xD800u && cp <= 0xDBFFu && p->pos + 6 <= p->len &&
                    p->src[p->pos] == '\\' && p->src[p->pos + 1] == 'u') {
                    int l0 = mrj_hex(p->src[p->pos + 2]), l1 = mrj_hex(p->src[p->pos + 3]);
                    int l2 = mrj_hex(p->src[p->pos + 4]), l3 = mrj_hex(p->src[p->pos + 5]);
                    if (l0 >= 0 && l1 >= 0 && l2 >= 0 && l3 >= 0) {
                        uint32_t lo = (uint32_t)((l0 << 12) | (l1 << 8) | (l2 << 4) | l3);
                        if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                            p->pos += 6;
                        }
                    }
                }
                if (!mrj_push_utf8(p->a, cp)) {
                    p->err = true;
                    return false;
                }
            } else {
                char out_c = e;
                if (e == 'n') out_c = '\n';
                else if (e == 'r') out_c = '\r';
                else if (e == 't') out_c = '\t';
                else if (e == 'b') out_c = '\b';
                else if (e == 'f') out_c = '\f';
                if (!mrj_grow_strs(p->a, 1)) {
                    p->err = true;
                    return false;
                }
                p->a->strs[p->a->str_cnt++] = out_c;
            }
        } else {
            if (!mrj_grow_strs(p->a, 1)) {
                p->err = true;
                return false;
            }
            p->a->strs[p->a->str_cnt++] = c;
        }
    }
    p->err = true;
    return false;
}

static uint32_t mrj_parse_val(MrJParser *p);

static uint32_t mrj_parse_arr(MrJParser *p) {
    p->pos++; /* '[' */
    mrj_ws(p);
    uint32_t *tmp = NULL;
    uint32_t cnt = 0, cap = 0;
    if (p->pos < p->len && p->src[p->pos] == ']') {
        p->pos++;
    } else {
        while (p->pos < p->len) {
            uint32_t vi = mrj_parse_val(p);
            if (p->err) {
                free(tmp);
                return UINT32_MAX;
            }
            if (cnt == cap) {
                uint32_t ncap = cap ? cap * 2u : 16u;
                uint32_t *np = (uint32_t *)realloc(tmp, (size_t)ncap * sizeof(uint32_t));
                if (!np) {
                    free(tmp);
                    p->err = true;
                    return UINT32_MAX;
                }
                tmp = np;
                cap = ncap;
            }
            tmp[cnt++] = vi;
            mrj_ws(p);
            if (p->pos < p->len && p->src[p->pos] == ',') {
                p->pos++;
                mrj_ws(p);
            } else if (p->pos < p->len && p->src[p->pos] == ']') {
                p->pos++;
                break;
            } else {
                free(tmp);
                p->err = true;
                return UINT32_MAX;
            }
        }
    }
    if (!mrj_grow_vals(p->a, 1) || !mrj_grow_elems(p->a, cnt)) {
        free(tmp);
        p->err = true;
        return UINT32_MAX;
    }
    uint32_t off = p->a->elem_cnt;
    if (cnt > 0) {
        memcpy(p->a->elems + off, tmp, (size_t)cnt * sizeof(uint32_t));
        p->a->elem_cnt += cnt;
    }
    free(tmp);
    uint32_t idx = p->a->val_cnt++;
    p->a->vals[idx].type = MRJ_ARR;
    p->a->vals[idx].len = cnt;
    p->a->vals[idx].u.off = off;
    return idx;
}

static uint32_t mrj_parse_obj(MrJParser *p) {
    p->pos++; /* '{' */
    mrj_ws(p);
    MrJPair *tmp = NULL;
    uint32_t cnt = 0, cap = 0;
    if (p->pos < p->len && p->src[p->pos] == '}') {
        p->pos++;
    } else {
        while (p->pos < p->len) {
            mrj_ws(p);
            uint32_t koff = 0, klen = 0;
            if (!mrj_parse_str_raw(p, &koff, &klen)) {
                free(tmp);
                return UINT32_MAX;
            }
            mrj_ws(p);
            if (p->pos >= p->len || p->src[p->pos] != ':') {
                free(tmp);
                p->err = true;
                return UINT32_MAX;
            }
            p->pos++;
            uint32_t vi = mrj_parse_val(p);
            if (p->err) {
                free(tmp);
                return UINT32_MAX;
            }
            if (cnt == cap) {
                uint32_t ncap = cap ? cap * 2u : 16u;
                MrJPair *np = (MrJPair *)realloc(tmp, (size_t)ncap * sizeof(MrJPair));
                if (!np) {
                    free(tmp);
                    p->err = true;
                    return UINT32_MAX;
                }
                tmp = np;
                cap = ncap;
            }
            tmp[cnt].key_off = koff;
            tmp[cnt].key_len = klen;
            tmp[cnt].val_idx = vi;
            cnt++;
            mrj_ws(p);
            if (p->pos < p->len && p->src[p->pos] == ',') {
                p->pos++;
                mrj_ws(p);
            } else if (p->pos < p->len && p->src[p->pos] == '}') {
                p->pos++;
                break;
            } else {
                free(tmp);
                p->err = true;
                return UINT32_MAX;
            }
        }
    }
    if (!mrj_grow_vals(p->a, 1) || !mrj_grow_pairs(p->a, cnt)) {
        free(tmp);
        p->err = true;
        return UINT32_MAX;
    }
    uint32_t off = p->a->pair_cnt;
    if (cnt > 0) {
        memcpy(p->a->pairs + off, tmp, (size_t)cnt * sizeof(MrJPair));
        p->a->pair_cnt += cnt;
    }
    free(tmp);
    uint32_t idx = p->a->val_cnt++;
    p->a->vals[idx].type = MRJ_OBJ;
    p->a->vals[idx].len = cnt;
    p->a->vals[idx].u.off = off;
    return idx;
}

static uint32_t mrj_parse_val(MrJParser *p) {
    mrj_ws(p);
    if (p->pos >= p->len || p->depth > 64) {
        p->err = true;
        return UINT32_MAX;
    }
    char c = p->src[p->pos];
    if (c == '{') {
        p->depth++;
        uint32_t r = mrj_parse_obj(p);
        p->depth--;
        return r;
    }
    if (c == '[') {
        p->depth++;
        uint32_t r = mrj_parse_arr(p);
        p->depth--;
        return r;
    }
    if (c == '"') {
        uint32_t off = 0, len = 0;
        if (!mrj_parse_str_raw(p, &off, &len)) return UINT32_MAX;
        if (!mrj_grow_vals(p->a, 1)) {
            p->err = true;
            return UINT32_MAX;
        }
        uint32_t idx = p->a->val_cnt++;
        p->a->vals[idx].type = MRJ_STR;
        p->a->vals[idx].len = len;
        p->a->vals[idx].u.off = off;
        return idx;
    }
    if (c == 't' && p->pos + 4 <= p->len && memcmp(p->src + p->pos, "true", 4) == 0) {
        p->pos += 4;
        if (!mrj_grow_vals(p->a, 1)) { p->err = true; return UINT32_MAX; }
        uint32_t idx = p->a->val_cnt++;
        p->a->vals[idx].type = MRJ_BOOL;
        p->a->vals[idx].bval = 1;
        return idx;
    }
    if (c == 'f' && p->pos + 5 <= p->len && memcmp(p->src + p->pos, "false", 5) == 0) {
        p->pos += 5;
        if (!mrj_grow_vals(p->a, 1)) { p->err = true; return UINT32_MAX; }
        uint32_t idx = p->a->val_cnt++;
        p->a->vals[idx].type = MRJ_BOOL;
        p->a->vals[idx].bval = 0;
        return idx;
    }
    if (c == 'n' && p->pos + 4 <= p->len && memcmp(p->src + p->pos, "null", 4) == 0) {
        p->pos += 4;
        if (!mrj_grow_vals(p->a, 1)) { p->err = true; return UINT32_MAX; }
        uint32_t idx = p->a->val_cnt++;
        p->a->vals[idx].type = MRJ_NULL;
        return idx;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        char *end = NULL;
        double num = strtod(p->src + p->pos, &end);
        if (!end || end == p->src + p->pos) {
            p->err = true;
            return UINT32_MAX;
        }
        p->pos = (size_t)(end - p->src);
        if (!mrj_grow_vals(p->a, 1)) { p->err = true; return UINT32_MAX; }
        uint32_t idx = p->a->val_cnt++;
        p->a->vals[idx].type = MRJ_NUM;
        p->a->vals[idx].u.num = num;
        return idx;
    }
    p->err = true;
    return UINT32_MAX;
}

static bool mrj_load_file(const char *path, MrJArena *a, uint32_t *out_root) {
    memset(a, 0, sizeof(*a));
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return false; }
    long sz = ftell(fp);
    if (sz <= 0 || sz > 64L * 1024L * 1024L) { fclose(fp); return false; }
    rewind(fp);
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(fp); return false; }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[got] = '\0';

    MrJParser p = { .src = buf, .len = got, .pos = 0, .a = a, .depth = 0, .err = false };
    uint32_t root = mrj_parse_val(&p);
    free(buf);
    if (p.err || root == UINT32_MAX) {
        mrj_free(a);
        return false;
    }
    *out_root = root;
    return true;
}

static const MrJVal *mrj_get(const MrJArena *a, uint32_t obj_idx, const char *key) {
    if (!a || obj_idx >= a->val_cnt || !key) return NULL;
    const MrJVal *obj = &a->vals[obj_idx];
    if (obj->type != MRJ_OBJ) return NULL;
    size_t klen = strlen(key);
    for (uint32_t i = 0; i < obj->len; i++) {
        const MrJPair *pr = &a->pairs[obj->u.off + i];
        if (pr->key_len == klen && memcmp(a->strs + pr->key_off, key, klen) == 0) {
            return &a->vals[pr->val_idx];
        }
    }
    return NULL;
}

static uint32_t mrj_get_idx(const MrJArena *a, uint32_t obj_idx, const char *key) {
    if (!a || obj_idx >= a->val_cnt || !key) return UINT32_MAX;
    const MrJVal *obj = &a->vals[obj_idx];
    if (obj->type != MRJ_OBJ) return UINT32_MAX;
    size_t klen = strlen(key);
    for (uint32_t i = 0; i < obj->len; i++) {
        const MrJPair *pr = &a->pairs[obj->u.off + i];
        if (pr->key_len == klen && memcmp(a->strs + pr->key_off, key, klen) == 0) {
            return pr->val_idx;
        }
    }
    return UINT32_MAX;
}

static const char *mrj_str(const MrJArena *a, const MrJVal *v, const char *def_val) {
    if (!a || !v || v->type != MRJ_STR) return def_val;
    return a->strs + v->u.off;
}

static double mrj_num(const MrJVal *v, double def_val) {
    if (!v || v->type != MRJ_NUM) return def_val;
    return v->u.num;
}

static int32_t mrj_int(const MrJVal *v, int32_t def_val) {
    if (!v || v->type != MRJ_NUM) return def_val;
    return (int32_t)v->u.num;
}

static bool mrj_bool(const MrJVal *v, bool def_val) {
    if (!v || v->type != MRJ_BOOL) return def_val;
    return v->bval != 0;
}

static void mrj_parse_buffs(const MrJArena *a, uint32_t arr_idx, ShRuleBuff *out, int32_t *out_count) {
    *out_count = 0;
    if (arr_idx == UINT32_MAX || arr_idx >= a->val_cnt) return;
    const MrJVal *arr = &a->vals[arr_idx];
    if (arr->type != MRJ_ARR) return;
    for (uint32_t i = 0; i < arr->len && *out_count < SH_RULES_MAX_BUFFS; i++) {
        uint32_t bi = a->elems[arr->u.off + i];
        if (bi >= a->val_cnt || a->vals[bi].type != MRJ_OBJ) continue;
        ShRuleBuff *dst = &out[*out_count];
        memset(dst, 0, sizeof(*dst));
        mr_copy_cstr(dst->key, sizeof(dst->key), mrj_str(a, mrj_get(a, bi, "key"), ""));
        uint32_t bb_idx = mrj_get_idx(a, bi, "bb");
        if (bb_idx != UINT32_MAX && a->vals[bb_idx].type == MRJ_OBJ) {
            const MrJVal *bb = &a->vals[bb_idx];
            for (uint32_t j = 0; j < bb->len; j++) {
                const MrJPair *pr = &a->pairs[bb->u.off + j];
                const MrJVal *pv = &a->vals[pr->val_idx];
                if (pv->type == MRJ_NUM) {
                    mr_bb_add_num(dst->bb, &dst->bb_count, a->strs + pr->key_off, pv->u.num);
                } else if (pv->type == MRJ_BOOL) {
                    mr_bb_add_num(dst->bb, &dst->bb_count, a->strs + pr->key_off, pv->bval ? 1.0 : 0.0);
                }
            }
        }
        uint32_t bbs_idx = mrj_get_idx(a, bi, "bbStr");
        if (bbs_idx != UINT32_MAX && a->vals[bbs_idx].type == MRJ_OBJ) {
            const MrJVal *bbs = &a->vals[bbs_idx];
            for (uint32_t j = 0; j < bbs->len; j++) {
                const MrJPair *pr = &a->pairs[bbs->u.off + j];
                const MrJVal *pv = &a->vals[pr->val_idx];
                if (pv->type == MRJ_STR) {
                    mr_bb_add_str(dst->bb_str, &dst->bb_str_count, a->strs + pr->key_off, a->strs + pv->u.off);
                }
            }
        }
        (*out_count)++;
    }
}

/* =========================================================================
 * Item Classification & Lookup Helpers
 * ========================================================================= */

SH_API ShItemCategory sh_item_meta_classify(const ShItemRuleDef *def) {
    if (!def) return SH_ITEM_CAT_BATTLE_STAT;
    if (strcmp(def->item_type, "MAGIC") == 0) return SH_ITEM_CAT_ART_MAGIC;
    if (def->can_give_bond) return SH_ITEM_CAT_MORPH_EMBLEM;
    for (int32_t i = 0; i < def->buff_count; i++) {
        const char *k = def->buffs[i].key;
        if (strcmp(k, "equip_destory_gain_random_coin") == 0 ||
            strcmp(k, "use_equip_reward_char_chess_bond_layer") == 0 ||
            strcmp(k, "use_equip_bond_layer") == 0 ||
            strcmp(k, "use_equip_reward_random_char_chess_in_shop") == 0 ||
            strcmp(k, "use_equip_take_shop") == 0 ||
            strcmp(k, "gain_coin_when_round_start") == 0 ||
            strcmp(k, "use_equip_reward_char_chess_with_same_bond") == 0 ||
            strcmp(k, "equip_destory_first_bond_char") == 0 ||
            strcmp(k, "use_equip_gain_coin_when_next_round_start") == 0 ||
            strcmp(k, "use_equip_next_gold") == 0 ||
            strcmp(k, "equip_destory_deployment_cnt_change") == 0 ||
            strcmp(k, "equip_use_deploy") == 0 ||
            strcmp(k, "use_equip_upgrade_char") == 0 ||
            strcmp(k, "use_equip_reward_char_chess") == 0 ||
            strcmp(k, "use_equip_reward_same_tier") == 0 ||
            strcmp(k, "use_equip_reward_special_goods_char_chess") == 0 ||
            strcmp(k, "use_equip_spe_goods_first_bond") == 0 ||
            strcmp(k, "use_equip_recruit_new_char_and_give_char_to_player_most_bond") == 0 ||
            strcmp(k, "equip_tier_recr_gift") == 0 ||
            strcmp(k, "use_equip_give_char_to_player_most_bond") == 0 ||
            strcmp(k, "use_equip_add_goods_rule_with_refresh_shop") == 0 ||
            strcmp(k, "equip_use_main_bond") == 0 ||
            strcmp(k, "equip_destory_gain_coin") == 0 ||
            strcmp(k, "use_equip_spe_goods_equip") == 0 ||
            strcmp(k, "equip_destory_skill_pool") == 0) {
            return SH_ITEM_CAT_CONSUMABLE;
        }
        if (strcmp(k, "equip_round_start_upgrade_char") == 0 ||
            strcmp(k, "sell_char_count_gain_equip_owner_bond") == 0 ||
            strcmp(k, "sell_char_count_gain_equip_owner_original") == 0 ||
            strcmp(k, "char_chess_transformation_equip") == 0 ||
            strcmp(k, "equip_with_another_gain_coin_when_gain_char") == 0 ||
            strcmp(k, "prep_end_act_bond") == 0) {
            return SH_ITEM_CAT_EQUIP_PASSIVE;
        }
    }
    return SH_ITEM_CAT_BATTLE_STAT;
}

static ShGarrisonEvent mr_parse_garrison_event(const char *s) {
    if (!s) return SH_GAR_EV_IN_BATTLE;
    if (strcmp(s, "SERVER_GAIN") == 0) return SH_GAR_EV_SERVER_GAIN;
    if (strcmp(s, "SERVER_PREP_START") == 0) return SH_GAR_EV_SERVER_PREP_START;
    if (strcmp(s, "SERVER_PREP_FIN") == 0) return SH_GAR_EV_SERVER_PREP_FIN;
    if (strcmp(s, "SERVER_CHESS_SOLD") == 0) return SH_GAR_EV_SERVER_CHESS_SOLD;
    if (strcmp(s, "SERVER_PRICE") == 0) return SH_GAR_EV_SERVER_PRICE;
    if (strcmp(s, "SERVER_REFRESH_SHOP") == 0) return SH_GAR_EV_SERVER_REFRESH;
    if (strcmp(s, "SERVER_BATTLE_FIN") == 0) return SH_GAR_EV_SERVER_BATTLE_FIN;
    return SH_GAR_EV_IN_BATTLE;
}

SH_API int32_t sh_rules_find_band(const ShMatchRulesCatalog *cat, const char *band_id) {
    if (!cat || !band_id) return -1;
    for (int32_t i = 0; i < cat->band_count; i++) {
        if (strcmp(cat->bands[i].band_id, band_id) == 0) return i;
    }
    return -1;
}

SH_API int32_t sh_rules_find_item(const ShMatchRulesCatalog *cat, const char *item_id) {
    if (!cat || !item_id) return -1;
    for (int32_t i = 0; i < cat->item_count; i++) {
        if (strcmp(cat->items[i].id, item_id) == 0) return i;
    }
    return -1;
}

SH_API int32_t sh_rules_find_garrison(const ShMatchRulesCatalog *cat, const char *garrison_id) {
    if (!cat || !garrison_id) return -1;
    for (int32_t i = 0; i < cat->garrison_count; i++) {
        if (strcmp(cat->garrisons[i].garrison_id, garrison_id) == 0) return i;
    }
    return -1;
}

SH_API int32_t sh_rules_find_bond(const ShMatchRulesCatalog *cat, const char *bond_id) {
    if (!cat || !bond_id) return -1;
    for (int32_t i = 0; i < cat->bond_count; i++) {
        if (strcmp(cat->bonds[i].bond_id, bond_id) == 0) return i;
    }
    return -1;
}

SH_API int32_t sh_rules_find_chess(const ShMatchRulesCatalog *cat, const char *chess_id) {
    if (!cat || !chess_id) return -1;
    for (int32_t i = 0; i < cat->chess_count; i++) {
        if (strcmp(cat->chess[i].chess_id, chess_id) == 0) return i;
    }
    return -1;
}

SH_API int32_t sh_rules_find_boss(const ShMatchRulesCatalog *cat, const char *boss_id) {
    if (!cat || !boss_id) return -1;
    for (int32_t i = 0; i < cat->boss_count; i++) {
        if (strcmp(cat->bosses[i].boss_id, boss_id) == 0) return i;
    }
    return -1;
}

SH_API int32_t sh_rules_find_pool(const ShMatchRulesCatalog *cat, const char *pool_id) {
    if (!cat || !pool_id) return -1;
    for (int32_t i = 0; i < cat->sp.pool_count; i++) {
        if (strcmp(cat->sp.pools[i].id, pool_id) == 0) return i;
    }
    return -1;
}

SH_API int32_t sh_rules_find_bounty(const ShMatchRulesCatalog *cat, const char *effect_id) {
    if (!cat || !effect_id) return -1;
    for (int32_t i = 0; i < cat->sp.bounty_count; i++) {
        if (strcmp(cat->sp.bounties[i].effect_id, effect_id) == 0) return i;
    }
    return -1;
}

SH_API int32_t sh_rules_find_tactic(const ShMatchRulesCatalog *cat, const char *effect_id) {
    if (!cat || !effect_id) return -1;
    for (int32_t i = 0; i < cat->sp.tactic_count; i++) {
        if (strcmp(cat->sp.tactics[i].effect_id, effect_id) == 0) return i;
    }
    return -1;
}

static bool mr_has_enemy(const ShMatchRulesCatalog *cat, const char *enemy_key) {
    if (!cat || !enemy_key || !*enemy_key) return false;
    if (cat->enemy_count == 0) return true; /* default catalog without full enemy list */
    for (int32_t i = 0; i < cat->enemy_count; i++) {
        if (strcmp(cat->enemy_keys[i], enemy_key) == 0) return true;
    }
    return false;
}

/* =========================================================================
 * Canonical Embedded Default Catalog Builders
 * ========================================================================= */

static void mr_add_default_band(ShMatchRulesCatalog *cat, const char *id, const char *name,
                                int32_t hp, const char *eff_id, const char *eff_name,
                                const char *buff_key, const char *k1, double v1,
                                const char *k2, double v2, const char *sk1, const char *sv1) {
    if (cat->band_count >= SH_RULES_MAX_BANDS) return;
    ShBandRuleDef *b = &cat->bands[cat->band_count++];
    memset(b, 0, sizeof(*b));
    mr_copy_cstr(b->band_id, sizeof(b->band_id), id);
    mr_copy_cstr(b->name, sizeof(b->name), name);
    mr_copy_cstr(b->effect_id, sizeof(b->effect_id), eff_id);
    mr_copy_cstr(b->effect_name, sizeof(b->effect_name), eff_name);
    b->total_hp = hp;
    if (buff_key && *buff_key) {
        ShRuleBuff *bf = &b->buffs[b->buff_count++];
        mr_copy_cstr(bf->key, sizeof(bf->key), buff_key);
        if (k1) mr_bb_add_num(bf->bb, &bf->bb_count, k1, v1);
        if (k2) mr_bb_add_num(bf->bb, &bf->bb_count, k2, v2);
        if (sk1 && sv1) mr_bb_add_str(bf->bb_str, &bf->bb_str_count, sk1, sv1);
    }
}

static void mr_band_append_buff(ShMatchRulesCatalog *cat, const char *band_id, const char *buff_key,
                                const char *k1, double v1, const char *k2, double v2,
                                const char *sk1, const char *sv1) {
    int32_t idx = sh_rules_find_band(cat, band_id);
    if (idx < 0 || cat->bands[idx].buff_count >= SH_RULES_MAX_BUFFS) return;
    ShRuleBuff *bf = &cat->bands[idx].buffs[cat->bands[idx].buff_count++];
    memset(bf, 0, sizeof(*bf));
    mr_copy_cstr(bf->key, sizeof(bf->key), buff_key);
    if (k1) mr_bb_add_num(bf->bb, &bf->bb_count, k1, v1);
    if (k2) mr_bb_add_num(bf->bb, &bf->bb_count, k2, v2);
    if (sk1 && sv1) mr_bb_add_str(bf->bb_str, &bf->bb_str_count, sk1, sv1);
}

static void mr_populate_default_40_bands(ShMatchRulesCatalog *cat) {
    cat->band_count = 0;
    /* All 40 official Stronghold Protocol strategies */
    mr_add_default_band(cat, "band_bldsk", "华法琳", 28, "aceffect_band_21", "重点监护",
        "prep_finish_char_bond_add_layer", "layer", 2, NULL, 0, NULL, NULL);
    mr_add_default_band(cat, "band_amiya", "阿米娅", 25, "aceffect_band_2", "众志合一",
        "env_gbuff_new_with_verify", "atk_1", 0.2, "value_1", 3, "key", "act1autochess_band2_buff");
    mr_add_default_band(cat, "band_duyaoy", "杜遥夜", 29, "aceffect_band_3", "广交豪杰",
        "band_first_self_refresh_present_char", "count", 1, NULL, 0, "bond", "yanShip");
    mr_add_default_band(cat, "band_sarkazb", "歌利亚", 45, "aceffect_band_4", "坚不可摧",
        NULL, NULL, 0, NULL, 0, NULL, NULL);
    mr_add_default_band(cat, "band_orchid", "梓兰", 30, "aceffect_band_5", "猎头顾问",
        "band_shop_refresh_copy_max_lv_char", "count", 1, NULL, 0, NULL, NULL);
    mr_band_append_buff(cat, "band_orchid", "preparation_start_gain_chess_from_round",
        "round", 10, "count", 1, "chess", "chess_item_4_01_e_a");
    mr_add_default_band(cat, "band_justin", "小贾斯汀", 23, "aceffect_band_6", "私募基金",
        "preparation_start_gain_chess_from_round", "round", 1, "count", 1, "chess", "chess_item_3_12_e_a");
    mr_band_append_buff(cat, "band_justin", "preparation_start_gain_chess_from_round", "round", 4, "count", 1, "chess", "chess_item_3_12_e_a");
    mr_band_append_buff(cat, "band_justin", "preparation_start_gain_chess_from_round", "round", 7, "count", 1, "chess", "chess_item_3_12_e_a");
    mr_band_append_buff(cat, "band_justin", "preparation_start_gain_chess_from_round", "round", 10, "count", 1, "chess", "chess_item_3_12_e_a");
    mr_add_default_band(cat, "band_ermengard", "埃芒加德", 27, "aceffect_band_28", "命结之秘",
        "env_gbuff_new_with_verify", "max_respawn_cnt", 3, NULL, 0, "key", "act1autochess_band28_buff");
    mr_add_default_band(cat, "band_lmlee", "老鲤", 27, "aceffect_band_8", "得闲饮茶",
        "give_coin_in_round", "round", 1, "coin", 0, NULL, NULL);
    mr_band_append_buff(cat, "band_lmlee", "give_coin_in_round", "round", 2, "coin", 0, NULL, NULL);
    mr_band_append_buff(cat, "band_lmlee", "give_coin_in_round", "round", 3, "coin", 15, NULL, NULL);
    mr_band_append_buff(cat, "band_lmlee", "prep_start_gain_chess_from_pool_in_round", "round", 3, "count", 1, "pool", "pool_chess_shop_2_reward");
    mr_band_append_buff(cat, "band_lmlee", "prep_start_gain_chess_from_pool_in_round", "round", 3, "count", 1, "pool", "pool_chess_shop_4_reward");
    mr_add_default_band(cat, "band_kirara", "绮良", 26, "aceffect_band_9", "通关奖励",
        "band_coin_cost_gain_random_char_by_shop_level", "coin_cnt", 20, "count", 1, NULL, NULL);
    mr_add_default_band(cat, "band_pepe", "佩佩", 23, "aceffect_band_10", "博学多通",
        "up_shop_next_refresh_must_present_bond_char", "cnt", 0, "price", 0, "bond", "sargonShip");
    {
        int32_t pi = sh_rules_find_band(cat, "band_pepe");
        if (pi >= 0) mr_bb_add_str(cat->bands[pi].buffs[0].bb_str, &cat->bands[pi].buffs[0].bb_str_count, "lvlist", "2,4,6");
    }
    mr_add_default_band(cat, "band_harold", "哈洛德", 23, "aceffect_band_11", "人才盲盒",
        "gain_bond_char_per_round", "round", 4, "preround", 2, "bond", "victoriaShip");
    mr_add_default_band(cat, "band_sciurus", "休露丝", 24, "aceffect_band_12", "雪域礼赠",
        "first_buy_in_round_char_price_change", "price", 1, NULL, 0, "bond", "kjeragShip");
    mr_add_default_band(cat, "band_paganini", "潘格尼尼", 24, "aceffect_band_14", "定制铳械",
        "band_cost_coin_reach_cnt_gain_chess_from_pool", "coin_cnt", 55, "count", 1, "pool", "pool_char_later");
    mr_add_default_band(cat, "band_clementia", "克莱门莎", 26, "aceffect_band_13", "崇高牺牲",
        "env_gbuff_new_with_verify", NULL, 0, NULL, 0, "key", "act1autochess_band13_buff");
    mr_add_default_band(cat, "band_emperor", "大帝", 26, "aceffect_band_16", "加急调派",
        "env_gbuff_new_with_verify", "respawn_time", -0.5, NULL, 0, "key", "act1autochess_band16_buff");
    mr_add_default_band(cat, "band_mberry", "桑葚", 28, "aceffect_band_17", "药枚实验",
        "env_gbuff_new_with_verify", "prob", 0.25, NULL, 0, "key", "act1autochess_band17_buff");
    mr_add_default_band(cat, "band_humus", "休谟斯", 24, "aceffect_band_18", "回收利用",
        "env_gbuff_new_with_verify", "sp", 3, NULL, 0, "key", "act1autochess_band18_buff");
    mr_add_default_band(cat, "band_quintus", "昆图斯", 31, "aceffect_band_20", "不稳定要素",
        "preparation_start_gain_chess_from_round", "round", 3, "count", 1, "chess", "chess_item_5_08_e_a");
    mr_add_default_band(cat, "band_yu", "余", 27, "aceffect_band_22", "文火慢炖",
        "round_start_bond_check_gain_layer", "round", 8, "factioncount", 1, NULL, NULL);
    {
        int32_t yi = sh_rules_find_band(cat, "band_yu");
        if (yi >= 0) {
            mr_bb_add_num(cat->bands[yi].buffs[0].bb, &cat->bands[yi].buffs[0].bb_count, "count1", 36);
            mr_bb_add_num(cat->bands[yi].buffs[0].bb, &cat->bands[yi].buffs[0].bb_count, "count2", 12);
        }
    }
    mr_add_default_band(cat, "band_doberm", "杜宾", 30, "aceffect_band_23", "加练！",
        "preparation_start_gain_chess_every_n_round", "round", 2, "count", 1, "chess", "chess_item_6_03_m");
    mr_add_default_band(cat, "band_cathy", "凯瑟琳", 26, "aceffect_band_26", "定向投放",
        "up_shop_add_special_goods", "count", 3, "choice", 1, "pool", "pool_equip_kathe");
    mr_add_default_band(cat, "band_malkie", "马克维茨", 28, "aceffect_band_24", "商业包装",
        "preparation_start_gain_chess_from_round", "round", 1, "count", 1, "chess", "chess_item_5_07_e_a");
    mr_add_default_band(cat, "band_qalaisa", "卡莱莎", 26, "aceffect_band_15", "食腐之蝶",
        "env_gbuff_new_with_verify", "atk", 0.2, "max_stack_cnt", 10, "key", "act1autochess_band15_buff");
    mr_add_default_band(cat, "band_chen", "陈", 22, "aceffect_band_19", "以己之长",
        "env_gbuff_new_with_verify", NULL, 0, NULL, 0, "key", "act1autochess_band19_buff");
    mr_add_default_band(cat, "band_damaztic", "“变形者集群”", 29, "aceffect_band_25", "变形同构",
        "preparation_start_gain_chess_from_round", "round", 5, "count", 1, "chess", "chess_item_6_09_e_a");
    mr_band_append_buff(cat, "band_damaztic", "preparation_start_gain_chess_from_round", "round", 10, "count", 1, "chess", "chess_item_6_09_e_a");
    mr_band_append_buff(cat, "band_damaztic", "preparation_start_gain_chess_from_round", "round", 15, "count", 1, "chess", "chess_item_6_09_e_a");
    mr_add_default_band(cat, "band_pith", "Pith", 24, "aceffect_band_27", "优等生",
        "preparation_start_gain_chess_from_round", "round", 1, "count", 1, "chess", "chess_char_1_15_a");
    mr_add_default_band(cat, "band_dusk", "夕", 28, "aceffect_band_29", "墨色真颜",
        "preparation_start_gain_chess_from_round", "round", 1, "count", 1, "chess", "chess_item_6_02_m");
    mr_band_append_buff(cat, "band_dusk", "env_gbuff_new_with_verify", "atk", 0.3, NULL, 0, "key", "act2autochess_band12_buff");
    mr_add_default_band(cat, "band_cannot", "坎诺特", 27, "aceffect_band_30", "利滚利",
        "coin_carry_over", "capital", 5, "interest", 1, NULL, NULL);
    {
        int32_t ci = sh_rules_find_band(cat, "band_cannot");
        if (ci >= 0) mr_bb_add_num(cat->bands[ci].buffs[0].bb, &cat->bands[ci].buffs[0].bb_count, "max", 1);
    }
    mr_add_default_band(cat, "band_ducklord", "鸭爵", 29, "aceffect_band_31", "“神秘顾客”",
        "round_start_all_player_change_enemy_2", "round", 5, "max", 2, "enemylist", "enemy_2002_bearmi_2,enemy_2034_sythef_2,enemy_2085_skzjxd_2,enemy_2001_duckmi_2");
    mr_add_default_band(cat, "band_lisa", "铃兰", 20, "aceffect_band_32", "御守之力",
        "round_start_activate_char_chess_effect_in_board", "count", 1, NULL, 0, "event_type", "SERVER_GAIN");
    mr_add_default_band(cat, "band_vodfox", "巫恋", 22, "aceffect_band_33", "替身娃娃",
        "first_sell_char_chess_exchange_char_chess_in_shop", "count", 1, NULL, 0, NULL, NULL);
    mr_add_default_band(cat, "band_ioleta", "伊奥莱塔·罗素", 29, "aceffect_band_34", "统御号令",
        "env_gbuff_new_with_verify", "atk_per_cnt", 0.1, "max_hp_per_cnt", 0.1, "key", "act2autochess_band3_buff");
    mr_add_default_band(cat, "band_jesica", "杰西卡", 22, "aceffect_band_35", "集结指示",
        "preparation_start_gain_chess_from_round", "round", 4, "count", 1, "chess", "chess_item_4_01_e_a");
    mr_band_append_buff(cat, "band_jesica", "preparation_start_gain_chess_from_round", "round", 7, "count", 1, "chess", "chess_item_4_01_e_a");
    mr_band_append_buff(cat, "band_jesica", "preparation_start_gain_chess_from_round", "round", 10, "count", 1, "chess", "chess_item_4_01_e_a");
    mr_band_append_buff(cat, "band_jesica", "preparation_start_gain_chess_from_round", "round", 13, "count", 1, "chess", "chess_item_4_01_e_a");
    mr_add_default_band(cat, "band_mlyss", "缪尔赛思", 28, "aceffect_band_36", "至纯凝结",
        "preparation_start_gain_chess_from_round", "round", 1, "count", 1, "chess", "chess_item_5_06_e_b");
    mr_add_default_band(cat, "band_makiri", "松桐", 24, "aceffect_band_37", "九流之缘",
        "round_start_gain_char_chess_in_shop_every_n_round", "round", 2, "count", 1, NULL, NULL);
    mr_add_default_band(cat, "band_fang", "芬", 24, "aceffect_band_38", "协力共进",
        "preparation_start_gain_chess_from_round", "round", 8, "count", 1, "chess", "chess_item_5_04_e_a");
    mr_band_append_buff(cat, "band_fang", "preparation_start_gain_chess_from_round", "round", 10, "count", 1, "chess", "chess_item_5_04_e_a");
    mr_band_append_buff(cat, "band_fang", "preparation_start_gain_chess_from_round", "round", 12, "count", 1, "chess", "chess_item_5_04_e_a");
    mr_band_append_buff(cat, "band_fang", "preparation_start_gain_chess_from_round", "round", 14, "count", 1, "chess", "chess_item_5_04_e_a");
    mr_add_default_band(cat, "band_mlynar", "玛恩纳", 24, "aceffect_band_39", "业务指标",
        "round_start_gain_coin_by_bond_char_chess_buy", "count", 1, "max_count", 3, "bond", "kazimierzShip");
    mr_add_default_band(cat, "band_chiave", "贾维", 23, "aceffect_band_40", "团伙行动",
        "refresh_shop_count_gain_coin_bond_char_chess", "refresh_count", 6, "max_count", 2, "bond", "siracusaShip");
    mr_add_default_band(cat, "band_narant", "娜仁图亚", 26, "aceffect_band_41", "见者有份",
        "preparation_start_add_special_goods_every_n_round", "round", 2, "refresh_cnt", 2, "pool", "pool_equip_narant");
    {
        int32_t ni = sh_rules_find_band(cat, "band_narant");
        if (ni >= 0) mr_bb_add_num(cat->bands[ni].buffs[0].bb, &cat->bands[ni].buffs[0].bb_count, "choice_cnt", 1);
    }
    mr_add_default_band(cat, "band_amedic", "Touch", 28, "aceffect_band_42", "外勤医疗",
        "auto_chess_change_map", "char_605_cmedic#1", 1, "char_613_acmedc#1", 0, "common_condition", "condition_golden_chess_le");
}

static void mr_add_default_bond(ShMatchRulesCatalog *cat, const char *id, const char *name,
                                bool is_core, ShBondCountMode mode, bool downward, int32_t max_cnt,
                                const int32_t *th, int32_t th_cnt) {
    if (cat->bond_count >= SH_RULES_MAX_BONDS) return;
    ShBondRuleDef *b = &cat->bonds[cat->bond_count++];
    memset(b, 0, sizeof(*b));
    mr_copy_cstr(b->bond_id, sizeof(b->bond_id), id);
    mr_copy_cstr(b->name, sizeof(b->name), name);
    b->is_core = is_core;
    b->count_mode = mode;
    b->downward = downward;
    b->max_count = max_cnt;
    b->threshold_count = th_cnt > 4 ? 4 : th_cnt;
    for (int32_t i = 0; i < b->threshold_count; i++) b->thresholds[i] = th[i];
}

static void mr_add_default_item(ShMatchRulesCatalog *cat, const char *id, const char *name,
                                const char *item_type, int32_t tier, bool is_golden, bool can_give_bond,
                                const char *give_bond_id, const char *buff_key,
                                const char *k1, double v1, const char *k2, double v2,
                                const char *sk1, const char *sv1) {
    if (cat->item_count >= SH_RULES_MAX_ITEMS) return;
    ShItemRuleDef *it = &cat->items[cat->item_count++];
    memset(it, 0, sizeof(*it));
    mr_copy_cstr(it->id, sizeof(it->id), id);
    char key_buf[60];
    mr_item_key_of(id, key_buf, sizeof(key_buf));
    mr_copy_cstr(it->item_key, sizeof(it->item_key), key_buf);
    snprintf(it->base_id, sizeof(it->base_id), "%s_a", key_buf);
    snprintf(it->golden_id, sizeof(it->golden_id), "%s_b", key_buf);
    mr_copy_cstr(it->name, sizeof(it->name), name);
    mr_copy_cstr(it->item_type, sizeof(it->item_type), item_type);
    if (give_bond_id) mr_copy_cstr(it->give_bond_id, sizeof(it->give_bond_id), give_bond_id);
    it->tier = tier;
    it->price = 2;
    it->is_golden = is_golden;
    it->can_give_bond = can_give_bond;
    if (buff_key && *buff_key) {
        ShRuleBuff *bf = &it->buffs[it->buff_count++];
        mr_copy_cstr(bf->key, sizeof(bf->key), buff_key);
        if (k1) mr_bb_add_num(bf->bb, &bf->bb_count, k1, v1);
        if (k2) mr_bb_add_num(bf->bb, &bf->bb_count, k2, v2);
        if (sk1 && sv1) mr_bb_add_str(bf->bb_str, &bf->bb_str_count, sk1, sv1);
    }
    it->category = sh_item_meta_classify(it);
}

static void mr_add_default_boss(ShMatchRulesCatalog *cat, const char *id, const char *name,
                                bool hidden, double bp0, double bp1, double bp2, double bp3) {
    if (cat->boss_count >= SH_RULES_MAX_BOSSES) return;
    ShBossRuleDef *b = &cat->bosses[cat->boss_count++];
    memset(b, 0, sizeof(*b));
    mr_copy_cstr(b->boss_id, sizeof(b->boss_id), id);
    mr_copy_cstr(b->name, sizeof(b->name), name);
    b->hidden = hidden;
    b->lpr = 10;
    b->blood_point[0] = bp0;
    b->blood_point[1] = bp1;
    b->blood_point[2] = bp2;
    b->blood_point[3] = bp3;
}

static void mr_populate_defaults(ShMatchRulesCatalog *cat) {
    memset(cat, 0, sizeof(*cat));
    cat->lp_cap_per_round = SH_UNITE_DEFAULT_LP_CAP;

    /* 1. SP Families (exact official Chinese text) */
    cat->sp.families[SH_SP_FAMILY_BOUNTY] = (ShSpFamilyDef){
        .family = SH_SP_FAMILY_BOUNTY, .key = "bounty",
        .name = "悬赏决策", .desc = "选定悬赏目标，获取额外奖励。"
    };
    cat->sp.families[SH_SP_FAMILY_SUPPLY] = (ShSpFamilyDef){
        .family = SH_SP_FAMILY_SUPPLY, .key = "supply",
        .name = "道具补给", .desc = "无需消耗资金，获得装备补给。"
    };
    cat->sp.families[SH_SP_FAMILY_SHOP] = (ShSpFamilyDef){
        .family = SH_SP_FAMILY_SHOP, .key = "shop",
        .name = "机密商店", .desc = "无需消耗资金，获得装备补给。"
    };
    cat->sp.families[SH_SP_FAMILY_TACTIC] = (ShSpFamilyDef){
        .family = SH_SP_FAMILY_TACTIC, .key = "tactic",
        .name = "战术决策", .desc = "进行协同调整，做好迎战准备。"
    };

    /* Default schedules (mode_multi_normal, mode_multi_hard, mode_single_hard) */
    {
        ShSpModeSchedule *ms = &cat->sp.schedules[cat->sp.schedule_count++];
        mr_copy_cstr(ms->mode_id, sizeof(ms->mode_id), "mode_multi_normal");
        ms->is_solo = false;
        ms->round_count = 3;
        ms->rounds[0] = (ShSpScheduleRound){
            .round = 3, .family_weight = { 0.5, 0.5, 0.0, 0.0 }, .cards = 6,
            .supply_lo = 1, .supply_hi = 3, .bounty_draft = SH_SP_BOUNTY_INITIAL,
            .event_ids = { "bounty_initial_1", "supply_r3", "", "" }
        };
        ms->rounds[1] = (ShSpScheduleRound){
            .round = 6, .family_weight = { 0.4, 0.3, 0.0, 0.3 }, .cards = 6,
            .supply_lo = 2, .supply_hi = 4, .bounty_draft = SH_SP_BOUNTY_INITIAL,
            .event_ids = { "bounty_initial_2", "supply_r6", "", "tactic_r6" }
        };
        ms->rounds[2] = (ShSpScheduleRound){
            .round = 9, .family_weight = { 0.5, 0.0, 0.25, 0.25 }, .cards = 6,
            .supply_lo = 3, .supply_hi = 6, .bounty_draft = SH_SP_BOUNTY_BOSS,
            .event_ids = { "bounty_boss_1", "", "shop_r9", "tactic_r9" }
        };

        ShSpModeSchedule *mh = &cat->sp.schedules[cat->sp.schedule_count++];
        mr_copy_cstr(mh->mode_id, sizeof(mh->mode_id), "mode_multi_hard");
        mh->is_solo = false;
        mh->round_count = 3;
        mh->rounds[0] = ms->rounds[0];
        mh->rounds[1] = ms->rounds[2];
        mh->rounds[2] = (ShSpScheduleRound){
            .round = 11, .family_weight = { 0.34, 0.0, 0.33, 0.33 }, .cards = 6,
            .supply_lo = 3, .supply_hi = 6, .bounty_draft = SH_SP_BOUNTY_HUNTER,
            .event_ids = { "bounty_hunter_1", "", "shop_r11", "tactic_r11" }
        };

        ShSpModeSchedule *sh = &cat->sp.schedules[cat->sp.schedule_count++];
        *sh = *mh;
        mr_copy_cstr(sh->mode_id, sizeof(sh->mode_id), "mode_single_hard");
        sh->is_solo = true;
        for (int32_t i = 0; i < sh->round_count; i++) sh->rounds[i].cards = 3;
    }

    /* Default canonical bounty cards (initial, boss, hunter, training) */
    {
        static const struct {
            const char *id, *name, *desc, *enemy;
            int32_t tier, coin, rounds, count;
            ShSpPayoutKind payout;
            bool multi, draft;
            int8_t pool;
        } kBounties[] = {
            { "bounty_init_1", "悬赏·源石虫群I", "接下来两场作战额外出现源石虫，击倒获得2资金", "enemy_1007_slime", 1, 2, 2, 3, SH_SP_PAYOUT_KILL, false, true, SH_SP_BOUNTY_INITIAL },
            { "bounty_init_2", "悬赏·游击先锋I", "接下来两场作战额外出现游击先锋，击倒获得2资金", "enemy_1000_gopro", 1, 2, 2, 2, SH_SP_PAYOUT_KILL, false, true, SH_SP_BOUNTY_INITIAL },
            { "bounty_init_3", "悬赏·萨卡兹哨兵II", "接下来两场作战额外出现萨卡兹哨兵，击倒获得3资金", "enemy_1020_sarkaz", 2, 3, 2, 2, SH_SP_PAYOUT_KILL, false, true, SH_SP_BOUNTY_INITIAL },
            { "bounty_init_4", "悬赏·重装突击手II", "接下来两场作战额外出现重装突击手，击倒获得3资金", "enemy_1021_heavy", 2, 3, 2, 1, SH_SP_PAYOUT_KILL, false, true, SH_SP_BOUNTY_INITIAL },
            { "bounty_init_5", "悬赏·术师队长III", "接下来两场作战额外出现术师队长，击倒获得4资金", "enemy_1022_caster", 3, 4, 2, 1, SH_SP_PAYOUT_KILL, false, true, SH_SP_BOUNTY_INITIAL },
            { "bounty_init_6", "悬赏·巨像前锋III", "接下来两场作战额外出现巨像前锋，击倒获得5资金", "enemy_1023_giant", 3, 5, 2, 1, SH_SP_PAYOUT_KILL, false, true, SH_SP_BOUNTY_INITIAL },
            { "bounty_boss_1", "悬赏·假想敌侦察", "下场作战额外出现强敌，击倒获得6资金", "enemy_1500_boss_b", 3, 6, 1, 1, SH_SP_PAYOUT_KILL, false, true, SH_SP_BOUNTY_BOSS },
            { "bounty_multi_1", "山海众头目·多轮悬赏", "之后的<@ba.vdown>每场</>作战额外出现头目，击倒获得4资金", "enemy_1099_multi", 3, 4, 99, 1, SH_SP_PAYOUT_KILL, true, false, -1 },
            { "train_perfect_1", "战术特训·飞行I", "下场作战额外出现无人机，若各自行动阶段就达成完美作战，获得1资金", "enemy_1005_yokai", 1, 1, 1, 2, SH_SP_PAYOUT_PERFECT, false, false, -1 },
            { "train_perfect_2", "战术特训·突击I", "下场作战额外出现突击手，若各自行动阶段就达成完美作战，获得2资金", "enemy_1006_rush", 1, 2, 1, 2, SH_SP_PAYOUT_PERFECT, false, false, -1 },
            { "train_perfect_3", "战术特训·重装II", "下场作战额外出现重装兵，若各自行动阶段就达成完美作战，获得3资金", "enemy_1008_tank", 2, 3, 1, 1, SH_SP_PAYOUT_PERFECT, false, false, -1 },
        };
        for (size_t i = 0; i < sizeof(kBounties) / sizeof(kBounties[0]); i++) {
            ShSpBountyDef *b = &cat->sp.bounties[cat->sp.bounty_count++];
            memset(b, 0, sizeof(*b));
            mr_copy_cstr(b->effect_id, sizeof(b->effect_id), kBounties[i].id);
            mr_copy_cstr(b->name, sizeof(b->name), kBounties[i].name);
            mr_copy_cstr(b->desc, sizeof(b->desc), kBounties[i].desc);
            mr_copy_cstr(b->desc_raw, sizeof(b->desc_raw), kBounties[i].desc);
            mr_copy_cstr(b->enemy_key, sizeof(b->enemy_key), kBounties[i].enemy);
            b->tier = kBounties[i].tier;
            b->coin = kBounties[i].coin;
            b->rounds = kBounties[i].rounds;
            b->count = kBounties[i].count;
            b->payout = kBounties[i].payout;
            b->multi_round = kBounties[i].multi;
            b->draft = kBounties[i].draft;
            b->draft_pool = kBounties[i].pool;
        }
    }

    /* Default canonical tactic cards covering all tactic buff keys */
    {
        ShSpTacticDef *t;
        t = &cat->sp.tactics[cat->sp.tactic_count++];
        mr_copy_cstr(t->effect_id, sizeof(t->effect_id), "allybuff_select_1");
        mr_copy_cstr(t->name, sizeof(t->name), "列装");
        mr_copy_cstr(t->desc, sizeof(t->desc), "你获得2件随机1阶装备，若存在其他队友则他们也获得");
        t->tactic_kind = SH_SP_TACTIC_ALLY; t->team = true;
        t->buff_count = 1;
        mr_copy_cstr(t->buffs[0].key, sizeof(t->buffs[0].key), "global_special_choice_gain_equip");
        mr_bb_add_num(t->buffs[0].bb, &t->buffs[0].bb_count, "count", 2);
        mr_bb_add_str(t->buffs[0].bb_str, &t->buffs[0].bb_str_count, "pool", "pool_equip_shop_1");

        t = &cat->sp.tactics[cat->sp.tactic_count++];
        mr_copy_cstr(t->effect_id, sizeof(t->effect_id), "allybuff_select_2_2");
        mr_copy_cstr(t->name, sizeof(t->name), "诗怀雅的盟誓");
        mr_copy_cstr(t->desc, sizeof(t->desc), "你的炎和投资人盟约层数+10，若存在其他队友则他们也获得");
        t->tactic_kind = SH_SP_TACTIC_ALLY; t->team = true;
        t->buff_count = 1;
        mr_copy_cstr(t->buffs[0].key, sizeof(t->buffs[0].key), "global_special_choice_bond_addlayer");
        mr_bb_add_num(t->buffs[0].bb, &t->buffs[0].bb_count, "count", 10);
        mr_bb_add_str(t->buffs[0].bb_str, &t->buffs[0].bb_str_count, "bond_list", "yanShip,investShip");

        t = &cat->sp.tactics[cat->sp.tactic_count++];
        mr_copy_cstr(t->effect_id, sizeof(t->effect_id), "allybuff_select_3");
        mr_copy_cstr(t->name, sizeof(t->name), "财富");
        mr_copy_cstr(t->desc, sizeof(t->desc), "你获得1资金，若存在其他队友则他们也获得");
        t->tactic_kind = SH_SP_TACTIC_ALLY; t->team = true;
        t->buff_count = 1;
        mr_copy_cstr(t->buffs[0].key, sizeof(t->buffs[0].key), "global_special_choice_gain_coin");
        mr_bb_add_num(t->buffs[0].bb, &t->buffs[0].bb_count, "count", 1);

        t = &cat->sp.tactics[cat->sp.tactic_count++];
        mr_copy_cstr(t->effect_id, sizeof(t->effect_id), "allybuff_select_4");
        mr_copy_cstr(t->name, sizeof(t->name), "补给");
        mr_copy_cstr(t->desc, sizeof(t->desc), "你接下来的2次刷新变为免费（可叠加），若存在其他队友则他们也获得");
        t->tactic_kind = SH_SP_TACTIC_ALLY; t->team = true;
        t->buff_count = 1;
        mr_copy_cstr(t->buffs[0].key, sizeof(t->buffs[0].key), "global_special_choice_refresh_free");
        mr_bb_add_num(t->buffs[0].bb, &t->buffs[0].bb_count, "count", 2);

        t = &cat->sp.tactics[cat->sp.tactic_count++];
        mr_copy_cstr(t->effect_id, sizeof(t->effect_id), "allybuff_select_5");
        mr_copy_cstr(t->name, sizeof(t->name), "整备");
        mr_copy_cstr(t->desc, sizeof(t->desc), "你接下来购买的1件装备变为进阶品质");
        t->tactic_kind = SH_SP_TACTIC_ALLY; t->team = false;
        t->buff_count = 1;
        mr_copy_cstr(t->buffs[0].key, sizeof(t->buffs[0].key), "single_special_choice_gloden_equip_chess");
        mr_bb_add_num(t->buffs[0].bb, &t->buffs[0].bb_count, "count", 1);

        t = &cat->sp.tactics[cat->sp.tactic_count++];
        mr_copy_cstr(t->effect_id, sizeof(t->effect_id), "allybuff_select_6");
        mr_copy_cstr(t->name, sizeof(t->name), "升华");
        mr_copy_cstr(t->desc, sizeof(t->desc), "你接下来购买的1名干员变为精锐状态");
        t->tactic_kind = SH_SP_TACTIC_ALLY; t->team = false;
        t->buff_count = 1;
        mr_copy_cstr(t->buffs[0].key, sizeof(t->buffs[0].key), "single_special_choice_gloden_char_chess");
        mr_bb_add_num(t->buffs[0].bb, &t->buffs[0].bb_count, "count", 1);

        t = &cat->sp.tactics[cat->sp.tactic_count++];
        mr_copy_cstr(t->effect_id, sizeof(t->effect_id), "allybuff_select_7_1");
        mr_copy_cstr(t->name, sizeof(t->name), "炎盟约驰援");
        mr_copy_cstr(t->desc, sizeof(t->desc), "你获得1名炎盟约的随机干员棋子");
        t->tactic_kind = SH_SP_TACTIC_ALLY; t->team = false;
        t->buff_count = 1;
        mr_copy_cstr(t->buffs[0].key, sizeof(t->buffs[0].key), "single_special_choice_gain_bond_chess");
        mr_bb_add_num(t->buffs[0].bb, &t->buffs[0].bb_count, "count", 1);
        mr_bb_add_str(t->buffs[0].bb_str, &t->buffs[0].bb_str_count, "bond", "yanShip");

        t = &cat->sp.tactics[cat->sp.tactic_count++];
        mr_copy_cstr(t->effect_id, sizeof(t->effect_id), "allybuff_select_11");
        mr_copy_cstr(t->name, sizeof(t->name), "自愈");
        mr_copy_cstr(t->desc, sizeof(t->desc), "我方单位每次受到伤害时回复50点生命值；若存在其他队友则他们也获得此效果");
        t->tactic_kind = SH_SP_TACTIC_ALLY; t->team = true;
        t->buff_count = 1;
        mr_copy_cstr(t->buffs[0].key, sizeof(t->buffs[0].key), "env_gbuff_new_with_verify");
        mr_bb_add_num(t->buffs[0].bb, &t->buffs[0].bb_count, "value", 50);
        mr_bb_add_str(t->buffs[0].bb_str, &t->buffs[0].bb_str_count, "key", "act1autochess_debuff_3");

        t = &cat->sp.tactics[cat->sp.tactic_count++];
        mr_copy_cstr(t->effect_id, sizeof(t->effect_id), "enemydebuff_select_8");
        mr_copy_cstr(t->name, sizeof(t->name), "裁决：脆弱");
        mr_copy_cstr(t->desc, sizeof(t->desc), "领袖敌人获得减益效果：防御力-200");
        t->tactic_kind = SH_SP_TACTIC_ENEMY_DEBUF; t->team = false;
        t->buff_count = 1;
        mr_copy_cstr(t->buffs[0].key, sizeof(t->buffs[0].key), "enemy_attribute_add");
        mr_bb_add_num(t->buffs[0].bb, &t->buffs[0].bb_count, "def", -200);
        mr_bb_add_str(t->buffs[0].bb_str, &t->buffs[0].bb_str_count, "enemy_level_type", "BOSS");
    }

    /* Default R11 shopDraft */
    cat->sp.shop_draft.valid = true;
    cat->sp.shop_draft.rounds[0] = 11;
    cat->sp.shop_draft.round_count = 1;
    cat->sp.shop_draft.slot_count = 6;
    cat->sp.shop_draft.slots[0].tier_weight[6] = 1.0;
    cat->sp.shop_draft.slots[1].tier_weight[6] = 1.0;
    cat->sp.shop_draft.slots[2].tier_weight[5] = 1.0;
    cat->sp.shop_draft.slots[3].coin_weight = 1.0;
    cat->sp.shop_draft.slots[4].tier_weight[3] = 1.0;
    cat->sp.shop_draft.slots[4].tier_weight[4] = 2.0;
    cat->sp.shop_draft.slots[4].tier_weight[5] = 3.0;
    cat->sp.shop_draft.slots[4].coin_weight = 2.0;
    cat->sp.shop_draft.slots[5] = cat->sp.shop_draft.slots[4];
    mr_copy_cstr(cat->sp.shop_draft.coin_item_id, sizeof(cat->sp.shop_draft.coin_item_id), "chess_item_1_03_e_a");

    /* Default pools */
    {
        ShSpPoolDef *pl = &cat->sp.pools[cat->sp.pool_count++];
        mr_copy_cstr(pl->id, sizeof(pl->id), "pool_equip_shop_1");
        pl->kind = 2; pl->tiers[0] = 1; pl->tier_count = 1;

        pl = &cat->sp.pools[cat->sp.pool_count++];
        mr_copy_cstr(pl->id, sizeof(pl->id), "pool_equip_kathe");
        pl->kind = 2; pl->max_tier_is_shop_level = true;
        mr_copy_cstr(pl->also[0], sizeof(pl->also[0]), "chess_item_5_08_e_a");
        pl->also_count = 1;

        pl = &cat->sp.pools[cat->sp.pool_count++];
        mr_copy_cstr(pl->id, sizeof(pl->id), "pool_equip_narant");
        pl->kind = 2; pl->max_tier_is_shop_level = true;

        pl = &cat->sp.pools[cat->sp.pool_count++];
        mr_copy_cstr(pl->id, sizeof(pl->id), "pool_chess_shop_2_reward");
        pl->kind = 1; pl->tier = 2; pl->min_tier = 1; pl->max_tier = 6;

        pl = &cat->sp.pools[cat->sp.pool_count++];
        mr_copy_cstr(pl->id, sizeof(pl->id), "pool_chess_shop_4_reward");
        pl->kind = 1; pl->tier = 4; pl->min_tier = 1; pl->max_tier = 6;

        pl = &cat->sp.pools[cat->sp.pool_count++];
        mr_copy_cstr(pl->id, sizeof(pl->id), "pool_char_later");
        pl->kind = 1; pl->golden = true; pl->min_tier = 4; pl->max_tier = 6;
        mr_copy_cstr(pl->bond, sizeof(pl->bond), "lateranoShip");
    }

    /* 2. All 40 official Bands */
    mr_populate_default_40_bands(cat);

    /* 3. Core + Add-on Bonds */
    {
        const int32_t th35[2] = { 3, 5 };
        const int32_t th24[2] = { 2, 4 };
        const int32_t th23[2] = { 2, 3 };
        const int32_t th1[1]  = { 1 };
        const int32_t th2[1]  = { 2 };
        const int32_t th3[1]  = { 3 };
        mr_add_default_bond(cat, "yanShip",       "炎",       true,  SH_BOND_MODE_BOARD, false, 0, th35, 2);
        mr_add_default_bond(cat, "victoriaShip",  "维多利亚", true,  SH_BOND_MODE_BOARD, false, 0, th35, 2);
        mr_add_default_bond(cat, "kjeragShip",    "谢拉格",   true,  SH_BOND_MODE_BOARD, false, 0, th35, 2);
        mr_add_default_bond(cat, "lateranoShip",  "拉特兰",   true,  SH_BOND_MODE_BOARD, false, 0, th35, 2);
        mr_add_default_bond(cat, "egirShip",      "阿戈尔",   true,  SH_BOND_MODE_BOARD, false, 0, th35, 2);
        mr_add_default_bond(cat, "kazimierzShip", "卡西米尔", true,  SH_BOND_MODE_BOARD, false, 0, th35, 2);
        mr_add_default_bond(cat, "sargonShip",    "萨尔贡",   true,  SH_BOND_MODE_BOARD, false, 0, th35, 2);
        mr_add_default_bond(cat, "siracusaShip",  "叙拉古",   true,  SH_BOND_MODE_BOARD, false, 0, th35, 2);
        mr_add_default_bond(cat, "maniShip",      "调和",     false, SH_BOND_MODE_BOARD, false, 0, th2,  1);
        mr_add_default_bond(cat, "deputShip",     "助力",     false, SH_BOND_MODE_BOARD, false, 0, th23, 2);
        mr_add_default_bond(cat, "visiShip",      "远见",     false, SH_BOND_MODE_BOARD_AND_DECK, false, 0, th2, 1);
        mr_add_default_bond(cat, "miraShip",      "奇迹",     false, SH_BOND_MODE_BOARD_AND_DECK, false, 0, th2, 1);
        mr_add_default_bond(cat, "investShip",    "投资人",   false, SH_BOND_MODE_BOARD_AND_DECK, false, 0, th2, 1);
        mr_add_default_bond(cat, "soloShip",      "独行",     false, SH_BOND_MODE_BOARD, true,  1, th1,  1);
        mr_add_default_bond(cat, "indomShip",     "不屈",     false, SH_BOND_MODE_BOARD, false, 0, th24, 2);
        mr_add_default_bond(cat, "raidShip",      "突袭",     false, SH_BOND_MODE_BOARD, false, 0, th24, 2);
        mr_add_default_bond(cat, "steadShip",     "坚守",     false, SH_BOND_MODE_BOARD, false, 0, th24, 2);
        mr_add_default_bond(cat, "swiftShip",     "迅捷",     false, SH_BOND_MODE_BOARD, false, 0, th24, 2);
        mr_add_default_bond(cat, "arcaneShip",    "奥术",     false, SH_BOND_MODE_BOARD, false, 0, th24, 2);
        mr_add_default_bond(cat, "preciShip",     "精准",     false, SH_BOND_MODE_BOARD, false, 0, th24, 2);
        mr_add_default_bond(cat, "skillfulShip",  "灵巧",     false, SH_BOND_MODE_BOARD, false, 0, th24, 2);
        mr_add_default_bond(cat, "goldenShip",    "绝技",     false, SH_BOND_MODE_BOARD_ALL_ELITE, false, 0, th3, 1);
        mr_add_default_bond(cat, "emptyShip",     "游侠",     false, SH_BOND_MODE_BOARD, false, 0, th1,  1);

        /* Add canonical add-on bond meta buffs (助力 / 远见 / 奇迹) */
        int32_t di = sh_rules_find_bond(cat, "deputShip");
        if (di >= 0) {
            ShRuleBuff *bf = &cat->bonds[di].buffs[cat->bonds[di].buff_count++];
            mr_copy_cstr(bf->key, sizeof(bf->key), "bond_activated_add_layer");
            mr_bb_add_num(bf->bb, &bf->bb_count, "layer", 4);
            mr_bb_add_num(bf->bb, &bf->bb_count, "more_layer", 8);
        }
        int32_t vi = sh_rules_find_bond(cat, "visiShip");
        if (vi >= 0) {
            ShRuleBuff *bf = &cat->bonds[vi].buffs[cat->bonds[vi].buff_count++];
            mr_copy_cstr(bf->key, sizeof(bf->key), "bond_layer_gain_coin");
            mr_bb_add_num(bf->bb, &bf->bb_count, "layer", 50);
            mr_bb_add_num(bf->bb, &bf->bb_count, "count", 5);
            bf = &cat->bonds[vi].buffs[cat->bonds[vi].buff_count++];
            mr_copy_cstr(bf->key, sizeof(bf->key), "bond_multi_layer_char_goods_price_bond_discount");
            mr_bb_add_num(bf->bb, &bf->bb_count, "layer1", 80);
            mr_bb_add_num(bf->bb, &bf->bb_count, "layer2", 150);
            mr_bb_add_num(bf->bb, &bf->bb_count, "discount", 1);
            mr_bb_add_str(bf->bb_str, &bf->bb_str_count, "bond", "visiShip");
        }
        int32_t mi = sh_rules_find_bond(cat, "miraShip");
        if (mi >= 0) {
            ShRuleBuff *bf = &cat->bonds[mi].buffs[cat->bonds[mi].buff_count++];
            mr_copy_cstr(bf->key, sizeof(bf->key), "bond_layer_gain_coin");
            mr_bb_add_num(bf->bb, &bf->bb_count, "layer", 100);
            mr_bb_add_num(bf->bb, &bf->bb_count, "count", 20);
            bf = &cat->bonds[mi].buffs[cat->bonds[mi].buff_count++];
            mr_copy_cstr(bf->key, sizeof(bf->key), "bond_refresh_shop_next_free");
            mr_bb_add_num(bf->bb, &bf->bb_count, "baseprob", 0.10);
            mr_bb_add_num(bf->bb, &bf->bb_count, "prob", 0.005);
        }
    }

    /* 4. Canonical Items (all consumables, progress items, emblems, arts) */
    mr_add_default_item(cat, "chess_item_1_03_e_a", "盟约之币", "EQUIP", 1, false, false, NULL,
        "equip_destory_gain_random_coin", "min", 1, "max", 1, NULL, NULL);
    mr_add_default_item(cat, "chess_item_1_03_e_b", "盟约之币·进阶", "EQUIP", 1, true, false, NULL,
        "equip_destory_gain_random_coin", "min", 2, "max", 2, NULL, NULL);
    mr_add_default_item(cat, "chess_item_1_04_e_a", "随身身份牌", "EQUIP", 1, false, false, NULL,
        "use_equip_reward_char_chess_bond_layer", "layer", 3, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_1_04_e_b", "随身身份牌·进阶", "EQUIP", 1, true, false, NULL,
        "use_equip_reward_char_chess_bond_layer", "layer", 6, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_2_02_e_a", "紧急调度券", "EQUIP", 2, false, false, NULL,
        "use_equip_reward_random_char_chess_in_shop", "count", 1, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_2_01_e_a", "不屈弹射器", "EQUIP", 2, false, false, "indomShip",
        "env_gbuff_new_with_verify", "max_hp", -0.3, "respawn_time", -0.3, "key", "act1autochess_equip_acarm056_global_buff");
    mr_add_default_item(cat, "chess_item_3_04_e_a", "炎国短刀", "EQUIP", 3, false, false, "yanShip",
        "env_gbuff_new_with_verify", "atk", 0.25, NULL, 0, "key", "attr_common_global_buff");
    mr_add_default_item(cat, "chess_item_3_12_e_a", "骑士储蓄罐", "EQUIP", 3, false, false, NULL,
        "equip_destory_gain_random_coin", "min", 2, "max", 4, NULL, NULL);
    mr_add_default_item(cat, "chess_item_4_01_e_a", "寻呼模块", "EQUIP", 4, false, false, NULL,
        "use_equip_reward_special_goods_char_chess", "refresh_cnt", 3, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_4_02_e_a", "人事部文档", "EQUIP", 4, false, false, NULL,
        "equip_destory_deployment_cnt_change", "count", 9, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_4_03_e_a", "见钱眼开玩偶", "EQUIP", 4, false, false, NULL,
        "use_equip_gain_coin_when_next_round_start", "count", 3, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_4_04_e_a", "精打细算玩偶", "EQUIP", 4, false, false, NULL,
        "gain_coin_when_round_start", "count", 1, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_5_04_e_a", "信标", "EQUIP", 5, false, false, NULL,
        "use_equip_recruit_new_char_and_give_char_to_player_most_bond", "refresh_cnt", 2, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_5_06_e_a", "博士投影", "EQUIP", 5, false, false, NULL,
        "equip_round_start_upgrade_char", NULL, 0, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_5_06_e_b", "博士投影·进阶", "EQUIP", 5, true, false, NULL,
        "use_equip_upgrade_char", NULL, 0, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_5_07_e_a", "商业包装方案", "EQUIP", 5, false, false, NULL,
        "sell_char_count_gain_equip_owner_bond", "count", 8, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_5_07_e_b", "商业包装方案·进阶", "EQUIP", 5, true, false, NULL,
        "sell_char_count_gain_equip_owner_bond", "count", 7, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_5_08_e_a", "突变细胞", "EQUIP", 5, false, false, NULL,
        "char_chess_transformation_equip", NULL, 0, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_5_09_e_a", "拟态物质", "EQUIP", 5, false, false, NULL,
        "use_equip_reward_char_chess", NULL, 0, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_6_03_e_a", "天师古鼎", "EQUIP", 6, false, false, NULL,
        "equip_with_another_gain_coin_when_gain_char", "count", 2, "max", 3, "other_equip", "chess_item_3_04_e_a,chess_item_3_04_e_b");
    {
        int32_t ci = sh_rules_find_item(cat, "chess_item_6_03_e_a");
        if (ci >= 0) mr_bb_add_str(cat->items[ci].buffs[0].bb_str, &cat->items[ci].buffs[0].bb_str_count, "bond", "yanShip");
    }
    mr_add_default_item(cat, "chess_item_6_09_e_a", "变形同构体", "EQUIP", 6, false, true, NULL,
        NULL, NULL, 0, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_6_09_e_b", "变形同构体·进阶", "EQUIP", 6, true, true, NULL,
        NULL, NULL, 0, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_6_01_m", "“神秘顾客”", "MAGIC", 6, false, false, NULL,
        "trap_disney_special", "count", 1, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_6_02_m", "画卷", "MAGIC", 6, false, false, NULL,
        "trap_copy_front_char", NULL, 0, NULL, 0, NULL, NULL);
    mr_add_default_item(cat, "chess_item_6_03_m", "教鞭", "MAGIC", 6, false, false, NULL,
        "trap_create_self_choice", NULL, 0, NULL, 0, "choice_event", "hunter_band_1");

    /* 5. All 10 Official Bosses (exact bloodPoint[4] values) */
    mr_add_default_boss(cat, "boss_1",  "假想敌：胄",         false, 247500, 675000,  1800000, 3600000);
    mr_add_default_boss(cat, "boss_2",  "假想敌：铳",         false, 225000, 400000,  800000,  3000000);
    mr_add_default_boss(cat, "boss_3",  "假想敌：管",         false, 285000, 708750,  2000000, 4000000);
    mr_add_default_boss(cat, "boss_4",  "盐风主教昆图斯",     false, 307500, 708750,  2100000, 4200000);
    mr_add_default_boss(cat, "boss_5",  "卢西恩，“猩红血钻”", false, 200000, 390000,  780000,  3000000);
    mr_add_default_boss(cat, "boss_6",  "阿利斯泰尔，帝国余晖", false, 285000, 705000, 1990000, 3980000);
    mr_add_default_boss(cat, "boss_7",  "“萨米的意志”",       false, 277500, 787500,  2000000, 4000000);
    mr_add_default_boss(cat, "boss_8",  "假想敌：胄",         true,  750000, 937500,  3600000, 7200000);
    mr_add_default_boss(cat, "boss_9",  "假想敌：铳",         true,  675000, 900000,  2800000, 3950000);
    mr_add_default_boss(cat, "boss_10", "假想敌：管",         true,  825000, 1012500, 3950000, 7900000);

    /* 6. Canonical Garrisons (covering SERVER_* prep handlers) */
    {
        ShGarrisonRuleDef *g;
        g = &cat->garrisons[cat->garrison_count++];
        mr_copy_cstr(g->garrison_id, sizeof(g->garrison_id), "garrison_04_a");
        mr_copy_cstr(g->effect_key, sizeof(g->effect_key), "SERVER_CHESS_PRICE");
        g->event_type = SH_GAR_EV_SERVER_PRICE;
        mr_bb_add_num(g->bb, &g->bb_count, "price", 1);

        g = &cat->garrisons[cat->garrison_count++];
        mr_copy_cstr(g->garrison_id, sizeof(g->garrison_id), "garrison_21_a");
        mr_copy_cstr(g->effect_key, sizeof(g->effect_key), "SERVER_ONCE_GOLD");
        g->event_type = SH_GAR_EV_SERVER_CHESS_SOLD;
        mr_bb_add_num(g->bb, &g->bb_count, "count", 2);

        g = &cat->garrisons[cat->garrison_count++];
        mr_copy_cstr(g->garrison_id, sizeof(g->garrison_id), "garrison_25_a");
        mr_copy_cstr(g->effect_key, sizeof(g->effect_key), "SERVER_ADD_BOND_CHESS_ALL");
        g->event_type = SH_GAR_EV_SERVER_GAIN;
        g->require_active = false;
        mr_bb_add_num(g->bb, &g->bb_count, "count", 2);

        g = &cat->garrisons[cat->garrison_count++];
        mr_copy_cstr(g->garrison_id, sizeof(g->garrison_id), "garrison_30_a");
        mr_copy_cstr(g->effect_key, sizeof(g->effect_key), "SERVER_ADD_BOND_METHOD");
        g->event_type = SH_GAR_EV_SERVER_GAIN;
        g->require_active = false;
        mr_bb_add_num(g->bb, &g->bb_count, "multi", 1);
        mr_bb_add_str(g->bb_str, &g->bb_str_count, "add_method", "shoplv");
        mr_bb_add_str(g->bb_str, &g->bb_str_count, "bond", "yanShip");

        g = &cat->garrisons[cat->garrison_count++];
        mr_copy_cstr(g->garrison_id, sizeof(g->garrison_id), "garrison_113_a");
        mr_copy_cstr(g->effect_key, sizeof(g->effect_key), "SERVER_GAIN_FREE_REFRESH_COUNT");
        g->event_type = SH_GAR_EV_SERVER_GAIN;
        mr_bb_add_num(g->bb, &g->bb_count, "count", 1);

        g = &cat->garrisons[cat->garrison_count++];
        mr_copy_cstr(g->garrison_id, sizeof(g->garrison_id), "garrison_123_a");
        mr_copy_cstr(g->effect_key, sizeof(g->effect_key), "SERVER_GAIN_BOND_LAYER_BY_REFRESH_CNT");
        g->event_type = SH_GAR_EV_SERVER_REFRESH;
        g->require_active = true;
        mr_bb_add_num(g->bb, &g->bb_count, "refresh_cnt", 1);
        mr_bb_add_num(g->bb, &g->bb_count, "layer", 4);
        mr_bb_add_str(g->bb_str, &g->bb_str_count, "bond", "siracusaShip");

        g = &cat->garrisons[cat->garrison_count++];
        mr_copy_cstr(g->garrison_id, sizeof(g->garrison_id), "garrison_60_a");
        mr_copy_cstr(g->effect_key, sizeof(g->effect_key), "SERVER_TRIGGER_ANOTHER");
        g->event_type = SH_GAR_EV_SERVER_PREP_START;
        g->in_board_only = true;
        mr_bb_add_str(g->bb_str, &g->bb_str_count, "scope", "front");
        mr_bb_add_str(g->bb_str, &g->bb_str_count, "event", "SERVER_GAIN");
    }

    /* 7. Default DIY & Stand-in sample entries for standalone mode */
    {
        ShChessRuleDef *c;
        /* Sample NORMAL droppable chess */
        c = &cat->chess[cat->chess_count++];
        mr_copy_cstr(c->chess_id, sizeof(c->chess_id), "chess_char_3_01_a");
        mr_copy_cstr(c->base_id, sizeof(c->base_id), "chess_char_3_01_a");
        mr_copy_cstr(c->golden_id, sizeof(c->golden_id), "chess_char_3_01_b");
        mr_copy_cstr(c->char_id, sizeof(c->char_id), "char_103_angel");
        mr_copy_cstr(c->name, sizeof(c->name), "能天使");
        mr_copy_cstr(c->chess_type, sizeof(c->chess_type), "NORMAL");
        c->tier = 3; c->price = 3; c->sell_price = 1;
        c->status_phase = 2; c->status_level = 1; c->status_skill_level = 4; c->status_equip_level = 0;
        mr_copy_cstr(c->bond_ids[0], sizeof(c->bond_ids[0]), "lateranoShip");
        c->bond_count = 1;
        mr_copy_cstr(c->garrison_ids[0], sizeof(c->garrison_ids[0]), "garrison_25_a");
        c->garrison_count = 1;
        c->has_backup = true;
        mr_copy_cstr(c->backup_char_id, sizeof(c->backup_char_id), "char_603_csnipe");
        c->backup_skill_index = 2;

        /* Sample PRESET non-droppable chess */
        c = &cat->chess[cat->chess_count++];
        mr_copy_cstr(c->chess_id, sizeof(c->chess_id), "chess_char_1_15_a");
        mr_copy_cstr(c->base_id, sizeof(c->base_id), "chess_char_1_15_a");
        mr_copy_cstr(c->golden_id, sizeof(c->golden_id), "chess_char_1_15_b");
        mr_copy_cstr(c->char_id, sizeof(c->char_id), "char_604_ccast");
        mr_copy_cstr(c->name, sizeof(c->name), "Pith");
        mr_copy_cstr(c->chess_type, sizeof(c->chess_type), "PRESET");
        c->tier = 1; c->price = 2; c->sell_price = 1;
        mr_copy_cstr(c->bond_ids[0], sizeof(c->bond_ids[0]), "yanShip");
        c->bond_count = 1;

        /* Sample DIY slots (t5 x2, t6 x2) */
        static const struct { const char *base, *gold; int32_t tier, eq_lv; } kDiySlots[] = {
            { "chess_char_5_diy1_a", "chess_char_5_diy1_b", 5, 1 },
            { "chess_char_5_diy2_a", "chess_char_5_diy2_b", 5, 1 },
            { "chess_char_6_diy1_a", "chess_char_6_diy1_b", 6, 3 },
            { "chess_char_6_diy2_a", "chess_char_6_diy2_b", 6, 3 },
        };
        for (size_t i = 0; i < 4; i++) {
            ShDiySlotDef *sd = &cat->diy.slots[cat->diy.slot_count++];
            mr_copy_cstr(sd->base_id, sizeof(sd->base_id), kDiySlots[i].base);
            mr_copy_cstr(sd->golden_id, sizeof(sd->golden_id), kDiySlots[i].gold);
            sd->tier = kDiySlots[i].tier;
            sd->shop_level = kDiySlots[i].tier;

            /* Normal DIY chess record */
            c = &cat->chess[cat->chess_count++];
            mr_copy_cstr(c->chess_id, sizeof(c->chess_id), kDiySlots[i].base);
            mr_copy_cstr(c->base_id, sizeof(c->base_id), kDiySlots[i].base);
            mr_copy_cstr(c->golden_id, sizeof(c->golden_id), kDiySlots[i].gold);
            mr_copy_cstr(c->chess_type, sizeof(c->chess_type), "DIY");
            c->is_diy = true; c->is_golden = false;
            c->tier = kDiySlots[i].tier; c->price = 4; c->sell_price = 1;
            c->status_phase = 2; c->status_level = 1; c->status_skill_level = 4; c->status_equip_level = 0;

            /* Elite DIY chess record */
            c = &cat->chess[cat->chess_count++];
            mr_copy_cstr(c->chess_id, sizeof(c->chess_id), kDiySlots[i].gold);
            mr_copy_cstr(c->base_id, sizeof(c->base_id), kDiySlots[i].base);
            mr_copy_cstr(c->golden_id, sizeof(c->golden_id), kDiySlots[i].gold);
            mr_copy_cstr(c->chess_type, sizeof(c->chess_type), "DIY");
            c->is_diy = true; c->is_golden = true;
            c->tier = kDiySlots[i].tier; c->price = 4; c->sell_price = 1;
            c->status_phase = 2; c->status_level = 60; c->status_skill_level = 7; c->status_equip_level = kDiySlots[i].eq_lv;
        }

        /* Sample DIY prototype + owned operator + backup units */
        mr_copy_cstr(cat->diy.proto_t5[cat->diy.proto_t5_count++], 64, "char_603_csnipe");
        mr_copy_cstr(cat->diy.proto_t5[cat->diy.proto_t5_count++], 64, "char_608_acpion");
        mr_copy_cstr(cat->diy.proto_t6[cat->diy.proto_t6_count++], 64, "char_608_acpion");
        cat->diy.locked[cat->diy.locked_count++] = (ShDiyLockedSel){ "char_603_csnipe", 5, 2, "" };
        cat->diy.locked[cat->diy.locked_count++] = (ShDiyLockedSel){ "char_608_acpion", 5, 2, "uniequip_002_acpion" };
        cat->diy.locked[cat->diy.locked_count++] = (ShDiyLockedSel){ "char_608_acpion", 6, 2, "uniequip_002_acpion" };
        mr_copy_cstr(cat->diy.owned_pool[cat->diy.owned_pool_count++], 64, "char_003_kalts");
        mr_copy_cstr(cat->diy.owned_pool[cat->diy.owned_pool_count++], 64, "char_172_svrash");
        mr_copy_cstr(cat->diy.excluded_collab[cat->diy.excluded_collab_count++], 64, "char_456_ash");

        /* DIY operator bonds */
        ShDiyOperatorDef *op;
        op = &cat->diy.operators[cat->diy.operator_count++];
        mr_copy_cstr(op->char_id, sizeof(op->char_id), "char_003_kalts");
        mr_copy_cstr(op->name, sizeof(op->name), "凯尔希");
        op->rarity = 6; mr_copy_cstr(op->bond_ids[0], 32, "emptyShip"); op->bond_count = 1;

        op = &cat->diy.operators[cat->diy.operator_count++];
        mr_copy_cstr(op->char_id, sizeof(op->char_id), "char_172_svrash");
        mr_copy_cstr(op->name, sizeof(op->name), "银灰");
        op->rarity = 6; mr_copy_cstr(op->bond_ids[0], 32, "kjeragShip"); op->bond_count = 1;

        op = &cat->diy.operators[cat->diy.operator_count++];
        mr_copy_cstr(op->char_id, sizeof(op->char_id), "char_603_csnipe");
        mr_copy_cstr(op->name, sizeof(op->name), "预备干员-狙击");
        op->rarity = 4; mr_copy_cstr(op->bond_ids[0], 32, "preciShip"); op->bond_count = 1;

        op = &cat->diy.operators[cat->diy.operator_count++];
        mr_copy_cstr(op->char_id, sizeof(op->char_id), "char_608_acpion");
        mr_copy_cstr(op->name, sizeof(op->name), "原型先锋");
        op->rarity = 6; mr_copy_cstr(op->bond_ids[0], 32, "swiftShip"); op->bond_count = 1;

        /* Backup units with normal + elite forms */
        ShBackupUnitDef *u;
        u = &cat->diy.units[cat->diy.unit_count++];
        mr_copy_cstr(u->char_id, sizeof(u->char_id), "char_603_csnipe");
        mr_copy_cstr(u->name, sizeof(u->name), "预备干员-狙击");
        mr_copy_cstr(u->profession, sizeof(u->profession), "SNIPER");
        mr_copy_cstr(u->position, sizeof(u->position), "RANGED");
        u->rarity = 4;
        u->form_count = 2;
        mr_copy_cstr(u->forms[0].status_key, 32, "2/1/4/0");
        u->forms[0].stats = (ShUnitStatsLite){ .max_hp = 1100, .atk = 420, .def = 130, .bat = 1.0, .aspd = 100, .cost = 12, .block_cnt = 1 };
        u->forms[0].skills[0] = (ShBackupSkillDef){ 2, "强力击·γ型", "" }; u->forms[0].skill_count = 1;
        mr_copy_cstr(u->forms[1].status_key, 32, "2/60/7/1");
        u->forms[1].stats = (ShUnitStatsLite){ .max_hp = 1400, .atk = 540, .def = 160, .bat = 1.0, .aspd = 100, .cost = 12, .block_cnt = 1 };
        u->forms[1].skills[0] = (ShBackupSkillDef){ 2, "强力击·γ型", "" }; u->forms[1].skill_count = 1;

        u = &cat->diy.units[cat->diy.unit_count++];
        mr_copy_cstr(u->char_id, sizeof(u->char_id), "char_003_kalts");
        mr_copy_cstr(u->name, sizeof(u->name), "凯尔希");
        mr_copy_cstr(u->profession, sizeof(u->profession), "MEDIC");
        mr_copy_cstr(u->position, sizeof(u->position), "RANGED");
        u->rarity = 6;
        u->form_count = 3;
        mr_copy_cstr(u->forms[0].status_key, 32, "2/1/4/0");
        u->forms[0].stats = (ShUnitStatsLite){ .max_hp = 1800, .atk = 450, .def = 180, .bat = 2.85, .aspd = 100, .cost = 20, .block_cnt = 1 };
        u->forms[0].skills[0] = (ShBackupSkillDef){ 0, "指令：结构加固", "" };
        u->forms[0].skills[1] = (ShBackupSkillDef){ 1, "指令：战术协同", "" };
        u->forms[0].skills[2] = (ShBackupSkillDef){ 2, "指令：熔毁", "token_10002_kalts_mon3tr" };
        u->forms[0].skill_count = 3;
        mr_copy_cstr(u->forms[0].tokens[0], 64, "token_10002_kalts_mon3tr");
        u->forms[0].token_count = 1;
        u->forms[1] = u->forms[0];
        mr_copy_cstr(u->forms[1].status_key, 32, "2/60/7/1");
        u->forms[1].stats.max_hp = 2100; u->forms[1].stats.atk = 520;
        u->forms[1].modules[0] = (ShBackupModuleDef){ "uniequip_002_kalts", "PHY-X", { .max_hp = 120, .atk = 45 } };
        u->forms[1].modules[1] = (ShBackupModuleDef){ "uniequip_isw_kalts", "ISW-A", { .atk = 90 } };
        u->forms[1].module_count = 2;
        u->forms[2] = u->forms[1];
        mr_copy_cstr(u->forms[2].status_key, 32, "2/60/7/3");
        u->forms[2].modules[0].attr_delta.atk = 70;
    }
}

/* =========================================================================
 * Official SP_DATA_DIR JSON Loaders
 * ========================================================================= */

static void mr_load_bands_json(ShMatchRulesCatalog *cat, const char *dir) {
    char path[512];
    snprintf(path, sizeof(path), "%s/bands.json", dir);
    MrJArena a; uint32_t root = 0;
    if (!mrj_load_file(path, &a, &root) || a.vals[root].type != MRJ_OBJ) return;
    cat->band_count = 0;
    const MrJVal *obj = &a.vals[root];
    for (uint32_t i = 0; i < obj->len && cat->band_count < SH_RULES_MAX_BANDS; i++) {
        const MrJPair *pr = &a.pairs[obj->u.off + i];
        uint32_t vi = pr->val_idx;
        if (a.vals[vi].type != MRJ_OBJ) continue;
        ShBandRuleDef *b = &cat->bands[cat->band_count++];
        memset(b, 0, sizeof(*b));
        mr_copy_cstr(b->band_id, sizeof(b->band_id), mrj_str(&a, mrj_get(&a, vi, "bandId"), a.strs + pr->key_off));
        mr_copy_cstr(b->name, sizeof(b->name), mrj_str(&a, mrj_get(&a, vi, "name"), b->band_id));
        mr_copy_cstr(b->icon_id, sizeof(b->icon_id), mrj_str(&a, mrj_get(&a, vi, "iconId"), ""));
        mr_copy_cstr(b->effect_id, sizeof(b->effect_id), mrj_str(&a, mrj_get(&a, vi, "effectId"), ""));
        mr_copy_cstr(b->effect_name, sizeof(b->effect_name), mrj_str(&a, mrj_get(&a, vi, "effectName"), ""));
        mr_copy_cstr(b->desc, sizeof(b->desc), mrj_str(&a, mrj_get(&a, vi, "desc"), ""));
        b->total_hp = mrj_int(mrj_get(&a, vi, "totalHp"), 25);
        mrj_parse_buffs(&a, mrj_get_idx(&a, vi, "buffs"), b->buffs, &b->buff_count);

        uint32_t sk_idx = mrj_get_idx(&a, vi, "skills");
        if (sk_idx != UINT32_MAX && a.vals[sk_idx].type == MRJ_ARR) {
            const MrJVal *sk_arr = &a.vals[sk_idx];
            for (uint32_t j = 0; j < sk_arr->len && b->skill_count < SH_BAND_MAX_SKILLS; j++) {
                uint32_t si = a.elems[sk_arr->u.off + j];
                if (a.vals[si].type != MRJ_OBJ) continue;
                ShBandSkillDef *s = &b->skills[b->skill_count++];
                memset(s, 0, sizeof(*s));
                mr_copy_cstr(s->effect_id, sizeof(s->effect_id), mrj_str(&a, mrj_get(&a, si, "effectId"), ""));
                mr_copy_cstr(s->next_effect_id, sizeof(s->next_effect_id), mrj_str(&a, mrj_get(&a, si, "next"), ""));
                mr_copy_cstr(s->unlock_type, sizeof(s->unlock_type), mrj_str(&a, mrj_get(&a, si, "unlockType"), ""));
                const char *tp = mrj_str(&a, mrj_get(&a, si, "type"), "NONE");
                s->type = strcmp(tp, "ACTIVE") == 0 ? SH_BAND_SKILL_ACTIVE :
                          strcmp(tp, "PASSIVE") == 0 ? SH_BAND_SKILL_PASSIVE : SH_BAND_SKILL_NONE;
                const char *av = mrj_str(&a, mrj_get(&a, si, "availType"), "");
                s->avail_type = strcmp(av, "ROUND_RESET") == 0 ? SH_BAND_AVAIL_ROUND_RESET :
                                strcmp(av, "ALL_LIMIT") == 0 ? SH_BAND_AVAIL_ALL_LIMIT :
                                strcmp(av, "COOLDOWN") == 0 ? SH_BAND_AVAIL_COOLDOWN : SH_BAND_AVAIL_UNLIMITED;
                s->avail_count = mrj_int(mrj_get(&a, si, "availCount"), 1);
                s->cost = mrj_int(mrj_get(&a, si, "cost"), 0);
                const char *tt = mrj_str(&a, mrj_get(&a, si, "targetType"), "NO_TARGET");
                s->target_type = strcmp(tt, "COMMON_CHESS") == 0 ? SH_BAND_TGT_COMMON_CHESS :
                                 strcmp(tt, "SHOP_SLOT") == 0 ? SH_BAND_TGT_SHOP_SLOT :
                                 strcmp(tt, "MAP_TILE") == 0 ? SH_BAND_TGT_MAP_TILE : SH_BAND_TGT_NO_TARGET;
                mr_copy_cstr(s->target_filter, sizeof(s->target_filter), mrj_str(&a, mrj_get(&a, si, "targetFilterType"), ""));
                mr_copy_cstr(s->target_tip, sizeof(s->target_tip), mrj_str(&a, mrj_get(&a, si, "targetTip"), ""));
                s->unusable_at_special_recruit = mrj_bool(mrj_get(&a, si, "unusableAtSpecialRecruit"), false);
                mr_copy_cstr(s->desc, sizeof(s->desc), mrj_str(&a, mrj_get(&a, si, "desc"), ""));
                mr_copy_cstr(s->desc_raw, sizeof(s->desc_raw), mrj_str(&a, mrj_get(&a, si, "descRaw"), s->desc));
                uint32_t up = mrj_get_idx(&a, si, "unlockParam");
                if (up != UINT32_MAX && a.vals[up].type == MRJ_ARR) {
                    const MrJVal *ua = &a.vals[up];
                    if (ua->len >= 1) {
                        const MrJVal *u0 = &a.vals[a.elems[ua->u.off]];
                        if (u0->type == MRJ_STR) mr_copy_cstr(s->unlock_param_a, sizeof(s->unlock_param_a), a.strs + u0->u.off);
                        else if (u0->type == MRJ_NUM) snprintf(s->unlock_param_a, sizeof(s->unlock_param_a), "%d", (int)u0->u.num);
                    }
                    if (ua->len >= 2) {
                        const MrJVal *u1 = &a.vals[a.elems[ua->u.off + 1]];
                        if (u1->type == MRJ_NUM) s->unlock_param_b = (int32_t)u1->u.num;
                        else if (u1->type == MRJ_STR) s->unlock_param_b = atoi(a.strs + u1->u.off);
                    }
                }
                mrj_parse_buffs(&a, mrj_get_idx(&a, si, "buffs"), s->buffs, &s->buff_count);
            }
        }
    }
    mrj_free(&a);
}

static void mr_load_items_json(ShMatchRulesCatalog *cat, const char *dir) {
    char path[512];
    snprintf(path, sizeof(path), "%s/items.json", dir);
    MrJArena a; uint32_t root = 0;
    if (!mrj_load_file(path, &a, &root) || a.vals[root].type != MRJ_OBJ) return;
    cat->item_count = 0;
    const MrJVal *obj = &a.vals[root];
    for (uint32_t i = 0; i < obj->len && cat->item_count < SH_RULES_MAX_ITEMS; i++) {
        const MrJPair *pr = &a.pairs[obj->u.off + i];
        uint32_t vi = pr->val_idx;
        if (a.vals[vi].type != MRJ_OBJ) continue;
        ShItemRuleDef *it = &cat->items[cat->item_count++];
        memset(it, 0, sizeof(*it));
        mr_copy_cstr(it->id, sizeof(it->id), mrj_str(&a, mrj_get(&a, vi, "id"), a.strs + pr->key_off));
        mr_item_key_of(it->id, it->item_key, sizeof(it->item_key));
        mr_copy_cstr(it->base_id, sizeof(it->base_id), mrj_str(&a, mrj_get(&a, vi, "baseId"), it->id));
        mr_copy_cstr(it->golden_id, sizeof(it->golden_id), mrj_str(&a, mrj_get(&a, vi, "goldenId"), ""));
        mr_copy_cstr(it->name, sizeof(it->name), mrj_str(&a, mrj_get(&a, vi, "name"), it->id));
        mr_copy_cstr(it->desc, sizeof(it->desc), mrj_str(&a, mrj_get(&a, vi, "desc"), ""));
        mr_copy_cstr(it->item_type, sizeof(it->item_type), mrj_str(&a, mrj_get(&a, vi, "itemType"), "EQUIP"));
        mr_copy_cstr(it->give_bond_id, sizeof(it->give_bond_id), mrj_str(&a, mrj_get(&a, vi, "giveBondId"), ""));
        it->tier = mrj_int(mrj_get(&a, vi, "tier"), 1);
        it->price = mrj_int(mrj_get(&a, vi, "price"), 2);
        it->is_golden = mrj_bool(mrj_get(&a, vi, "isGolden"), mr_ends_with(it->id, "_b"));
        it->hide_in_shop = mrj_bool(mrj_get(&a, vi, "hideInShop"), false) || mrj_bool(mrj_get(&a, vi, "shopExcluded"), false);
        it->can_give_bond = mrj_bool(mrj_get(&a, vi, "canGiveBond"), false);
        mrj_parse_buffs(&a, mrj_get_idx(&a, vi, "buffs"), it->buffs, &it->buff_count);
        it->category = sh_item_meta_classify(it);
    }
    mrj_free(&a);
}

static void mr_load_garrisons_json(ShMatchRulesCatalog *cat, const char *dir) {
    char path[512];
    snprintf(path, sizeof(path), "%s/garrisons.json", dir);
    MrJArena a; uint32_t root = 0;
    if (!mrj_load_file(path, &a, &root) || a.vals[root].type != MRJ_OBJ) return;
    cat->garrison_count = 0;
    const MrJVal *obj = &a.vals[root];
    for (uint32_t i = 0; i < obj->len && cat->garrison_count < SH_RULES_MAX_GARRISONS; i++) {
        const MrJPair *pr = &a.pairs[obj->u.off + i];
        uint32_t vi = pr->val_idx;
        if (a.vals[vi].type != MRJ_OBJ) continue;
        ShGarrisonRuleDef *g = &cat->garrisons[cat->garrison_count++];
        memset(g, 0, sizeof(*g));
        mr_copy_cstr(g->garrison_id, sizeof(g->garrison_id), mrj_str(&a, mrj_get(&a, vi, "garrisonId"), a.strs + pr->key_off));
        mr_copy_cstr(g->effect_key, sizeof(g->effect_key), mrj_str(&a, mrj_get(&a, vi, "effectKey"), ""));
        g->event_type = mr_parse_garrison_event(mrj_str(&a, mrj_get(&a, vi, "eventType"), "IN_BATTLE"));
        mr_copy_cstr(g->desc, sizeof(g->desc), mrj_str(&a, mrj_get(&a, vi, "desc"), ""));
        g->require_active = mr_require_active_desc(g->desc);

        uint32_t bb_idx = mrj_get_idx(&a, vi, "bb");
        if (bb_idx != UINT32_MAX && a.vals[bb_idx].type == MRJ_OBJ) {
            const MrJVal *bb = &a.vals[bb_idx];
            for (uint32_t j = 0; j < bb->len; j++) {
                const MrJPair *bp = &a.pairs[bb->u.off + j];
                if (a.vals[bp->val_idx].type == MRJ_NUM) {
                    mr_bb_add_num(g->bb, &g->bb_count, a.strs + bp->key_off, a.vals[bp->val_idx].u.num);
                }
            }
        }
        uint32_t bbs_idx = mrj_get_idx(&a, vi, "bbStr");
        if (bbs_idx != UINT32_MAX && a.vals[bbs_idx].type == MRJ_OBJ) {
            const MrJVal *bbs = &a.vals[bbs_idx];
            for (uint32_t j = 0; j < bbs->len; j++) {
                const MrJPair *bp = &a.pairs[bbs->u.off + j];
                if (a.vals[bp->val_idx].type == MRJ_STR) {
                    mr_bb_add_str(g->bb_str, &g->bb_str_count, a.strs + bp->key_off, a.strs + a.vals[bp->val_idx].u.off);
                }
            }
        }
        g->in_board_only = strcmp(mr_bb_str(g->bb_str, g->bb_str_count, "conditionkey", ""), "character_target_inboard") == 0;
    }
    mrj_free(&a);
}

static void mr_load_bonds_json(ShMatchRulesCatalog *cat, const char *dir) {
    char path[512];
    snprintf(path, sizeof(path), "%s/bonds.json", dir);
    MrJArena a; uint32_t root = 0;
    if (!mrj_load_file(path, &a, &root) || a.vals[root].type != MRJ_OBJ) return;
    cat->bond_count = 0;
    const MrJVal *obj = &a.vals[root];
    for (uint32_t i = 0; i < obj->len && cat->bond_count < SH_RULES_MAX_BONDS; i++) {
        const MrJPair *pr = &a.pairs[obj->u.off + i];
        uint32_t vi = pr->val_idx;
        if (a.vals[vi].type != MRJ_OBJ) continue;
        ShBondRuleDef *b = &cat->bonds[cat->bond_count++];
        memset(b, 0, sizeof(*b));
        mr_copy_cstr(b->bond_id, sizeof(b->bond_id), mrj_str(&a, mrj_get(&a, vi, "bondId"), a.strs + pr->key_off));
        mr_copy_cstr(b->name, sizeof(b->name), mrj_str(&a, mrj_get(&a, vi, "name"), b->bond_id));
        mr_copy_cstr(b->effect_id, sizeof(b->effect_id), mrj_str(&a, mrj_get(&a, vi, "effectId"), ""));
        b->is_core = mrj_bool(mrj_get(&a, vi, "isCore"), false);
        b->no_stack = mrj_bool(mrj_get(&a, vi, "noStack"), false);
        const char *cm = mrj_str(&a, mrj_get(&a, vi, "countMode"), "BOARD");
        const char *tt = mrj_str(&a, mrj_get(&a, vi, "thresholdTemplate"), "");
        b->downward = strcmp(tt, "count_threshold_downward") == 0;
        b->max_count = mrj_int(mrj_get(&a, vi, "maxCount"), 1);
        if (strcmp(cm, "BOARD_ALL_CHESS") == 0 || strcmp(tt, "count_threshold_upward_golden") == 0) {
            b->count_mode = SH_BOND_MODE_BOARD_ALL_ELITE;
        } else if (strcmp(cm, "BOARD_AND_DECK") == 0) {
            b->count_mode = SH_BOND_MODE_BOARD_AND_DECK;
        } else {
            b->count_mode = SH_BOND_MODE_BOARD;
        }
        uint32_t th_idx = mrj_get_idx(&a, vi, "thresholds");
        if (th_idx != UINT32_MAX && a.vals[th_idx].type == MRJ_ARR) {
            const MrJVal *ta = &a.vals[th_idx];
            for (uint32_t j = 0; j < ta->len && b->threshold_count < 4; j++) {
                b->thresholds[b->threshold_count++] = mrj_int(&a.vals[a.elems[ta->u.off + j]], 2);
            }
        }
        if (b->threshold_count == 0) {
            b->thresholds[0] = mrj_int(mrj_get(&a, vi, "activeCount"), 2);
            b->threshold_count = 1;
        }
        mrj_parse_buffs(&a, mrj_get_idx(&a, vi, "buffs"), b->buffs, &b->buff_count);
    }
    mrj_free(&a);
}

static void mr_load_bosses_and_enemies_json(ShMatchRulesCatalog *cat, const char *dir) {
    char path[512];
    snprintf(path, sizeof(path), "%s/bosses.json", dir);
    MrJArena a; uint32_t root = 0;
    if (mrj_load_file(path, &a, &root) && a.vals[root].type == MRJ_OBJ) {
        cat->boss_count = 0;
        const MrJVal *obj = &a.vals[root];
        for (uint32_t i = 0; i < obj->len && cat->boss_count < SH_RULES_MAX_BOSSES; i++) {
            const MrJPair *pr = &a.pairs[obj->u.off + i];
            uint32_t vi = pr->val_idx;
            if (a.vals[vi].type != MRJ_OBJ) continue;
            ShBossRuleDef *b = &cat->bosses[cat->boss_count++];
            memset(b, 0, sizeof(*b));
            mr_copy_cstr(b->boss_id, sizeof(b->boss_id), mrj_str(&a, mrj_get(&a, vi, "bossId"), a.strs + pr->key_off));
            mr_copy_cstr(b->enemy_key, sizeof(b->enemy_key), mrj_str(&a, mrj_get(&a, vi, "enemyKey"), ""));
            mr_copy_cstr(b->name, sizeof(b->name), mrj_str(&a, mrj_get(&a, vi, "name"), b->boss_id));
            b->hidden = mrj_bool(mrj_get(&a, vi, "hidden"), false);
            b->lpr = mrj_int(mrj_get(&a, vi, "lpr"), 10);
            uint32_t bp = mrj_get_idx(&a, vi, "bloodPoint");
            if (bp != UINT32_MAX && a.vals[bp].type == MRJ_OBJ) {
                b->blood_point[0] = mrj_num(mrj_get(&a, bp, "FUNNY"), 250000.0);
                b->blood_point[1] = mrj_num(mrj_get(&a, bp, "NORMAL"), 675000.0);
                b->blood_point[2] = mrj_num(mrj_get(&a, bp, "HARD"), 1800000.0);
                b->blood_point[3] = mrj_num(mrj_get(&a, bp, "ABYSS"), 3600000.0);
            }
        }
        mrj_free(&a);
    }

    snprintf(path, sizeof(path), "%s/enemies.json", dir);
    if (mrj_load_file(path, &a, &root) && a.vals[root].type == MRJ_OBJ) {
        cat->enemy_count = 0;
        const MrJVal *obj = &a.vals[root];
        for (uint32_t i = 0; i < obj->len && cat->enemy_count < SH_RULES_MAX_ENEMIES; i++) {
            const MrJPair *pr = &a.pairs[obj->u.off + i];
            mr_copy_str(cat->enemy_keys[cat->enemy_count], SH_RULES_ID_MAX, a.strs + pr->key_off, pr->key_len);
            cat->enemy_count++;
        }
        mrj_free(&a);
    }
}

static void mr_load_chess_json(ShMatchRulesCatalog *cat, const char *dir) {
    char path[512];
    snprintf(path, sizeof(path), "%s/chess.json", dir);
    MrJArena a; uint32_t root = 0;
    if (!mrj_load_file(path, &a, &root) || a.vals[root].type != MRJ_OBJ) return;
    cat->chess_count = 0;
    const MrJVal *obj = &a.vals[root];
    for (uint32_t i = 0; i < obj->len && cat->chess_count < SH_RULES_MAX_CHESS; i++) {
        const MrJPair *pr = &a.pairs[obj->u.off + i];
        uint32_t vi = pr->val_idx;
        if (a.vals[vi].type != MRJ_OBJ) continue;
        ShChessRuleDef *c = &cat->chess[cat->chess_count++];
        memset(c, 0, sizeof(*c));
        mr_copy_cstr(c->chess_id, sizeof(c->chess_id), mrj_str(&a, mrj_get(&a, vi, "chessId"), a.strs + pr->key_off));
        mr_copy_cstr(c->base_id, sizeof(c->base_id), mrj_str(&a, mrj_get(&a, vi, "baseId"), c->chess_id));
        mr_copy_cstr(c->golden_id, sizeof(c->golden_id), mrj_str(&a, mrj_get(&a, vi, "goldenId"), ""));
        mr_copy_cstr(c->char_id, sizeof(c->char_id), mrj_str(&a, mrj_get(&a, vi, "charId"), ""));
        mr_copy_cstr(c->name, sizeof(c->name), mrj_str(&a, mrj_get(&a, vi, "name"), c->chess_id));
        mr_copy_cstr(c->chess_type, sizeof(c->chess_type), mrj_str(&a, mrj_get(&a, vi, "chessType"), "NORMAL"));
        c->tier = mrj_int(mrj_get(&a, vi, "tier"), 1);
        c->price = mrj_int(mrj_get(&a, vi, "price"), 2);
        c->sell_price = mrj_int(mrj_get(&a, vi, "sellPrice"), 1);
        c->is_golden = mrj_bool(mrj_get(&a, vi, "isGolden"), false);
        c->is_diy = mrj_bool(mrj_get(&a, vi, "isDiy"), false);
        c->is_hidden = mrj_bool(mrj_get(&a, vi, "isHidden"), false);
        uint32_t st = mrj_get_idx(&a, vi, "status");
        if (st != UINT32_MAX && a.vals[st].type == MRJ_OBJ) {
            c->status_phase = mrj_int(mrj_get(&a, st, "phase"), 2);
            c->status_level = mrj_int(mrj_get(&a, st, "level"), 1);
            c->status_skill_level = mrj_int(mrj_get(&a, st, "skillLevel"), 4);
            c->status_equip_level = mrj_int(mrj_get(&a, st, "equipLevel"), 0);
        }
        uint32_t bs = mrj_get_idx(&a, vi, "bonds");
        if (bs != UINT32_MAX && a.vals[bs].type == MRJ_ARR) {
            const MrJVal *ba = &a.vals[bs];
            for (uint32_t j = 0; j < ba->len && c->bond_count < 6; j++) {
                mr_copy_cstr(c->bond_ids[c->bond_count++], 32, mrj_str(&a, &a.vals[a.elems[ba->u.off + j]], ""));
            }
        }
        uint32_t gs = mrj_get_idx(&a, vi, "garrisonIds");
        if (gs != UINT32_MAX && a.vals[gs].type == MRJ_ARR) {
            const MrJVal *ga = &a.vals[gs];
            for (uint32_t j = 0; j < ga->len && c->garrison_count < 4; j++) {
                mr_copy_cstr(c->garrison_ids[c->garrison_count++], 32, mrj_str(&a, &a.vals[a.elems[ga->u.off + j]], ""));
            }
        }
        uint32_t bk = mrj_get_idx(&a, vi, "backup");
        if (bk != UINT32_MAX && a.vals[bk].type == MRJ_OBJ) {
            const char *bchar = mrj_str(&a, mrj_get(&a, bk, "charId"), "");
            if (*bchar) {
                c->has_backup = true;
                mr_copy_cstr(c->backup_char_id, sizeof(c->backup_char_id), bchar);
                c->backup_skill_index = mrj_int(mrj_get(&a, bk, "skillIndex"), 0);
                mr_copy_cstr(c->backup_uni_equip_id, sizeof(c->backup_uni_equip_id),
                             mrj_str(&a, mrj_get(&a, bk, "uniEquipId"), ""));
            }
        }
    }
    mrj_free(&a);
}

static void mr_load_choices_and_effects_json(ShMatchRulesCatalog *cat, const char *dir) {
    char path[512];
    MrJArena eff_a; uint32_t eff_root = 0;
    bool has_eff = false;
    snprintf(path, sizeof(path), "%s/effects.json", dir);
    if (mrj_load_file(path, &eff_a, &eff_root) && eff_a.vals[eff_root].type == MRJ_OBJ) {
        has_eff = true;
    }

    snprintf(path, sizeof(path), "%s/choices.json", dir);
    MrJArena a; uint32_t root = 0;
    if (!mrj_load_file(path, &a, &root) || a.vals[root].type != MRJ_OBJ) {
        if (has_eff) mrj_free(&eff_a);
        return;
    }

    /* Families */
    uint32_t fams = mrj_get_idx(&a, root, "families");
    if (fams != UINT32_MAX && a.vals[fams].type == MRJ_OBJ) {
        static const char *kFamKeys[4] = { "bounty", "supply", "shop", "tactic" };
        for (int32_t f = 0; f < 4; f++) {
            uint32_t fi = mrj_get_idx(&a, fams, kFamKeys[f]);
            if (fi != UINT32_MAX && a.vals[fi].type == MRJ_OBJ) {
                mr_copy_cstr(cat->sp.families[f].name, sizeof(cat->sp.families[f].name),
                             mrj_str(&a, mrj_get(&a, fi, "name"), cat->sp.families[f].name));
                mr_copy_cstr(cat->sp.families[f].desc, sizeof(cat->sp.families[f].desc),
                             mrj_str(&a, mrj_get(&a, fi, "desc"), cat->sp.families[f].desc));
            }
        }
    }

    /* Cards: bounty & tactic */
    uint32_t cards_obj = mrj_get_idx(&a, root, "cards");
    if (cards_obj != UINT32_MAX && a.vals[cards_obj].type == MRJ_OBJ) {
        uint32_t barr = mrj_get_idx(&a, cards_obj, "bounty");
        if (barr != UINT32_MAX && a.vals[barr].type == MRJ_ARR) {
            cat->sp.bounty_count = 0;
            const MrJVal *ba = &a.vals[barr];
            for (uint32_t i = 0; i < ba->len && cat->sp.bounty_count < SH_SP_MAX_BOUNTY_CARDS; i++) {
                uint32_t ci = a.elems[ba->u.off + i];
                if (a.vals[ci].type != MRJ_OBJ) continue;
                ShSpBountyDef *b = &cat->sp.bounties[cat->sp.bounty_count++];
                memset(b, 0, sizeof(*b));
                mr_copy_cstr(b->effect_id, sizeof(b->effect_id), mrj_str(&a, mrj_get(&a, ci, "effectId"), ""));
                mr_copy_cstr(b->name, sizeof(b->name), mrj_str(&a, mrj_get(&a, ci, "name"), b->effect_id));
                mr_copy_cstr(b->desc, sizeof(b->desc), mrj_str(&a, mrj_get(&a, ci, "desc"), ""));
                mr_copy_cstr(b->enemy_key, sizeof(b->enemy_key), mrj_str(&a, mrj_get(&a, ci, "enemyKey"), ""));
                b->tier = mrj_int(mrj_get(&a, ci, "tier"), 1);
                b->coin = mrj_int(mrj_get(&a, ci, "coin"), 1);
                b->rounds = mrj_int(mrj_get(&a, ci, "rounds"), 1);
                b->count = mrj_int(mrj_get(&a, ci, "count"), 1);
                b->series = mrj_int(mrj_get(&a, ci, "series"), 0);
                const char *po = mrj_str(&a, mrj_get(&a, ci, "payout"), "kill");
                b->payout = strcmp(po, "perfect") == 0 ? SH_SP_PAYOUT_PERFECT : SH_SP_PAYOUT_KILL;
                b->multi_round = mrj_bool(mrj_get(&a, ci, "multiRound"), b->rounds >= 90);
                const MrJVal *dv = mrj_get(&a, ci, "draft");
                b->draft = dv ? mrj_bool(dv, false) : (b->payout != SH_SP_PAYOUT_PERFECT);
                const char *dp = mrj_str(&a, mrj_get(&a, ci, "draftPool"), "");
                b->draft_pool = strcmp(dp, "initial") == 0 ? SH_SP_BOUNTY_INITIAL :
                                strcmp(dp, "boss") == 0 ? SH_SP_BOUNTY_BOSS :
                                strcmp(dp, "hunter") == 0 ? SH_SP_BOUNTY_HUNTER : -1;
                if (has_eff) {
                    uint32_t ei = mrj_get_idx(&eff_a, eff_root, b->effect_id);
                    if (ei != UINT32_MAX) {
                        mr_copy_cstr(b->desc_raw, sizeof(b->desc_raw),
                                     mrj_str(&eff_a, mrj_get(&eff_a, ei, "descRaw"), b->desc));
                    }
                }
                if (!b->desc_raw[0]) mr_copy_cstr(b->desc_raw, sizeof(b->desc_raw), b->desc);
            }
        }

        uint32_t tarr = mrj_get_idx(&a, cards_obj, "tactic");
        if (tarr != UINT32_MAX && a.vals[tarr].type == MRJ_ARR) {
            cat->sp.tactic_count = 0;
            const MrJVal *ta = &a.vals[tarr];
            for (uint32_t i = 0; i < ta->len && cat->sp.tactic_count < SH_SP_MAX_TACTIC_CARDS; i++) {
                uint32_t ci = a.elems[ta->u.off + i];
                if (a.vals[ci].type != MRJ_OBJ) continue;
                ShSpTacticDef *t = &cat->sp.tactics[cat->sp.tactic_count++];
                memset(t, 0, sizeof(*t));
                mr_copy_cstr(t->effect_id, sizeof(t->effect_id), mrj_str(&a, mrj_get(&a, ci, "effectId"), ""));
                mr_copy_cstr(t->name, sizeof(t->name), mrj_str(&a, mrj_get(&a, ci, "name"), t->effect_id));
                mr_copy_cstr(t->desc, sizeof(t->desc), mrj_str(&a, mrj_get(&a, ci, "desc"), ""));
                mr_copy_cstr(t->stage_id, sizeof(t->stage_id), mrj_str(&a, mrj_get(&a, ci, "stageId"), ""));
                t->team = mrj_bool(mrj_get(&a, ci, "team"), false);
                const char *kd = mrj_str(&a, mrj_get(&a, ci, "kind"), "ally");
                t->tactic_kind = strcmp(kd, "enemyDebuff") == 0 ? SH_SP_TACTIC_ENEMY_DEBUF :
                                 strcmp(kd, "terrain") == 0 ? SH_SP_TACTIC_TERRAIN : SH_SP_TACTIC_ALLY;
                if (has_eff) {
                    uint32_t ei = mrj_get_idx(&eff_a, eff_root, t->effect_id);
                    if (ei != UINT32_MAX) {
                        mrj_parse_buffs(&eff_a, mrj_get_idx(&eff_a, ei, "buffs"), t->buffs, &t->buff_count);
                    }
                }
            }
        }
    }

    /* Pools */
    uint32_t pools_obj = mrj_get_idx(&a, root, "pools");
    if (pools_obj != UINT32_MAX && a.vals[pools_obj].type == MRJ_OBJ) {
        cat->sp.pool_count = 0;
        const MrJVal *po = &a.vals[pools_obj];
        for (uint32_t i = 0; i < po->len && cat->sp.pool_count < SH_SP_MAX_POOLS; i++) {
            const MrJPair *pr = &a.pairs[po->u.off + i];
            uint32_t vi = pr->val_idx;
            if (a.vals[vi].type != MRJ_OBJ) continue;
            ShSpPoolDef *pl = &cat->sp.pools[cat->sp.pool_count++];
            memset(pl, 0, sizeof(*pl));
            mr_copy_str(pl->id, sizeof(pl->id), a.strs + pr->key_off, pr->key_len);
            const char *kd = mrj_str(&a, mrj_get(&a, vi, "kind"), "");
            pl->kind = strcmp(kd, "chess") == 0 ? 1 : strcmp(kd, "equip") == 0 ? 2 : 0;
            pl->golden = mrj_bool(mrj_get(&a, vi, "golden"), false);
            pl->tier = mrj_int(mrj_get(&a, vi, "tier"), 0);
            pl->min_tier = mrj_int(mrj_get(&a, vi, "minTier"), 1);
            const MrJVal *mt = mrj_get(&a, vi, "maxTier");
            if (mt && mt->type == MRJ_STR && strcmp(a.strs + mt->u.off, "shopLevel") == 0) {
                pl->max_tier_is_shop_level = true;
                pl->max_tier = 6;
            } else {
                pl->max_tier = mrj_int(mt, 6);
            }
            mr_copy_cstr(pl->bond, sizeof(pl->bond), mrj_str(&a, mrj_get(&a, vi, "bond"), ""));
            uint32_t ts = mrj_get_idx(&a, vi, "tiers");
            if (ts != UINT32_MAX && a.vals[ts].type == MRJ_ARR) {
                for (uint32_t j = 0; j < a.vals[ts].len && pl->tier_count < 6; j++) {
                    pl->tiers[pl->tier_count++] = mrj_int(&a.vals[a.elems[a.vals[ts].u.off + j]], 1);
                }
            }
            uint32_t warr = mrj_get_idx(&a, vi, "weighted");
            if (warr != UINT32_MAX && a.vals[warr].type == MRJ_ARR) {
                pl->has_weights = true;
                for (uint32_t j = 0; j < a.vals[warr].len && pl->item_count < SH_SP_MAX_POOL_ITEMS; j++) {
                    uint32_t pair_i = a.elems[a.vals[warr].u.off + j];
                    if (a.vals[pair_i].type == MRJ_ARR && a.vals[pair_i].len >= 2) {
                        mr_copy_cstr(pl->items[pl->item_count], SH_RULES_ID_MAX,
                                     mrj_str(&a, &a.vals[a.elems[a.vals[pair_i].u.off]], ""));
                        pl->weights[pl->item_count] = mrj_num(&a.vals[a.elems[a.vals[pair_i].u.off + 1]], 1.0);
                        pl->item_count++;
                    }
                }
            } else {
                uint32_t iarr = mrj_get_idx(&a, vi, "items");
                if (iarr != UINT32_MAX && a.vals[iarr].type == MRJ_ARR) {
                    for (uint32_t j = 0; j < a.vals[iarr].len && pl->item_count < SH_SP_MAX_POOL_ITEMS; j++) {
                        mr_copy_cstr(pl->items[pl->item_count], SH_RULES_ID_MAX,
                                     mrj_str(&a, &a.vals[a.elems[a.vals[iarr].u.off + j]], ""));
                        pl->weights[pl->item_count] = 1.0;
                        pl->item_count++;
                    }
                }
            }
            uint32_t gw = mrj_get_idx(&a, vi, "goldenWeights");
            if (gw != UINT32_MAX && a.vals[gw].type == MRJ_ARR) {
                pl->has_golden_weights = true;
                for (uint32_t j = 0; j < a.vals[gw].len && (int32_t)j < pl->item_count; j++) {
                    pl->golden_weights[j] = mrj_num(&a.vals[a.elems[a.vals[gw].u.off + j]], 0.0);
                }
            }
            uint32_t also = mrj_get_idx(&a, vi, "also");
            if (also != UINT32_MAX && a.vals[also].type == MRJ_ARR) {
                for (uint32_t j = 0; j < a.vals[also].len && pl->also_count < 8; j++) {
                    mr_copy_cstr(pl->also[pl->also_count++], SH_RULES_ID_MAX,
                                 mrj_str(&a, &a.vals[a.elems[a.vals[also].u.off + j]], ""));
                }
            }
        }
    }

    /* Schedule */
    uint32_t sch_obj = mrj_get_idx(&a, root, "schedule");
    if (sch_obj != UINT32_MAX && a.vals[sch_obj].type == MRJ_OBJ) {
        cat->sp.schedule_count = 0;
        const MrJVal *so = &a.vals[sch_obj];
        for (uint32_t i = 0; i < so->len && cat->sp.schedule_count < SH_RULES_MAX_MODES; i++) {
            const MrJPair *pr = &a.pairs[so->u.off + i];
            uint32_t mi = pr->val_idx;
            if (a.vals[mi].type != MRJ_OBJ) continue;
            ShSpModeSchedule *ms = &cat->sp.schedules[cat->sp.schedule_count++];
            memset(ms, 0, sizeof(*ms));
            mr_copy_str(ms->mode_id, sizeof(ms->mode_id), a.strs + pr->key_off, pr->key_len);
            ms->is_solo = strstr(ms->mode_id, "single") != NULL || strstr(ms->mode_id, "training") != NULL;
            uint32_t rds = mrj_get_idx(&a, mi, "rounds");
            if (rds != UINT32_MAX && a.vals[rds].type == MRJ_OBJ) {
                const MrJVal *ro = &a.vals[rds];
                for (uint32_t j = 0; j < ro->len && ms->round_count < SH_SP_MAX_SCHEDULE_ROUNDS; j++) {
                    const MrJPair *rp = &a.pairs[ro->u.off + j];
                    uint32_t rvi = rp->val_idx;
                    if (a.vals[rvi].type != MRJ_OBJ) continue;
                    ShSpScheduleRound *sr = &ms->rounds[ms->round_count++];
                    memset(sr, 0, sizeof(*sr));
                    sr->round = atoi(a.strs + rp->key_off);
                    sr->cards = mrj_int(mrj_get(&a, rvi, "cards"), ms->is_solo ? 3 : 6);
                    sr->supply_lo = 1; sr->supply_hi = 6;
                    sr->bounty_draft = -1;
                    const char *bd = mrj_str(&a, mrj_get(&a, rvi, "bountyDraft"), "");
                    if (strcmp(bd, "initial") == 0) sr->bounty_draft = SH_SP_BOUNTY_INITIAL;
                    else if (strcmp(bd, "boss") == 0) sr->bounty_draft = SH_SP_BOUNTY_BOSS;
                    else if (strcmp(bd, "hunter") == 0) sr->bounty_draft = SH_SP_BOUNTY_HUNTER;
                    uint32_t st = mrj_get_idx(&a, rvi, "supplyTiers");
                    if (st != UINT32_MAX && a.vals[st].type == MRJ_ARR && a.vals[st].len >= 2) {
                        sr->supply_lo = mrj_int(&a.vals[a.elems[a.vals[st].u.off]], 1);
                        sr->supply_hi = mrj_int(&a.vals[a.elems[a.vals[st].u.off + 1]], 6);
                    }
                    uint32_t fa = mrj_get_idx(&a, rvi, "families");
                    if (fa != UINT32_MAX && a.vals[fa].type == MRJ_ARR) {
                        for (uint32_t k = 0; k < a.vals[fa].len; k++) {
                            uint32_t fvi = a.elems[a.vals[fa].u.off + k];
                            const char *fk = mrj_str(&a, mrj_get(&a, fvi, "family"), "");
                            double fw = mrj_num(mrj_get(&a, fvi, "weight"), 1.0);
                            if (strcmp(fk, "bounty") == 0) sr->family_weight[SH_SP_FAMILY_BOUNTY] = fw;
                            else if (strcmp(fk, "supply") == 0) sr->family_weight[SH_SP_FAMILY_SUPPLY] = fw;
                            else if (strcmp(fk, "shop") == 0) sr->family_weight[SH_SP_FAMILY_SHOP] = fw;
                            else if (strcmp(fk, "tactic") == 0) sr->family_weight[SH_SP_FAMILY_TACTIC] = fw;
                        }
                    }
                    uint32_t evs = mrj_get_idx(&a, rvi, "events");
                    if (evs != UINT32_MAX && a.vals[evs].type == MRJ_OBJ) {
                        static const char *kFK[4] = { "bounty", "supply", "shop", "tactic" };
                        for (int32_t f = 0; f < 4; f++) {
                            uint32_t earr = mrj_get_idx(&a, evs, kFK[f]);
                            if (earr != UINT32_MAX && a.vals[earr].type == MRJ_ARR && a.vals[earr].len > 0) {
                                mr_copy_cstr(sr->event_ids[f], SH_RULES_ID_MAX,
                                             mrj_str(&a, &a.vals[a.elems[a.vals[earr].u.off]], ""));
                            }
                        }
                    }
                }
            }
        }
    }

    /* shopDraft & tacticDraft */
    uint32_t sd_idx = mrj_get_idx(&a, root, "shopDraft");
    if (sd_idx != UINT32_MAX && a.vals[sd_idx].type == MRJ_OBJ) {
        ShSpShopDraftSpec *sd = &cat->sp.shop_draft;
        memset(sd, 0, sizeof(*sd));
        sd->valid = true;
        mr_copy_cstr(sd->coin_item_id, sizeof(sd->coin_item_id),
                     mrj_str(&a, mrj_get(&a, sd_idx, "coin"), "chess_item_1_03_e_a"));
        uint32_t rds = mrj_get_idx(&a, sd_idx, "rounds");
        if (rds != UINT32_MAX && a.vals[rds].type == MRJ_ARR) {
            for (uint32_t i = 0; i < a.vals[rds].len && sd->round_count < 8; i++) {
                sd->rounds[sd->round_count++] = mrj_int(&a.vals[a.elems[a.vals[rds].u.off + i]], 11);
            }
        }
        uint32_t sls = mrj_get_idx(&a, sd_idx, "slots");
        if (sls != UINT32_MAX && a.vals[sls].type == MRJ_ARR) {
            for (uint32_t i = 0; i < a.vals[sls].len && sd->slot_count < SH_SP_MAX_DRAFT_CARDS; i++) {
                uint32_t si = a.elems[a.vals[sls].u.off + i];
                if (a.vals[si].type != MRJ_OBJ) continue;
                ShSpShopSlotSpec *sl = &sd->slots[sd->slot_count++];
                for (uint32_t j = 0; j < a.vals[si].len; j++) {
                    const MrJPair *sp = &a.pairs[a.vals[si].u.off + j];
                    const char *k = a.strs + sp->key_off;
                    double w = mrj_num(&a.vals[sp->val_idx], 0.0);
                    if (strcmp(k, "coin") == 0) sl->coin_weight = w;
                    else {
                        int32_t t = atoi(k);
                        if (t >= 1 && t <= 6) sl->tier_weight[t] = w;
                    }
                }
            }
        }
        uint32_t iw = mrj_get_idx(&a, sd_idx, "itemWeights");
        if (iw != UINT32_MAX && a.vals[iw].type == MRJ_OBJ) {
            for (uint32_t j = 0; j < a.vals[iw].len && sd->weight_count < 32; j++) {
                const MrJPair *wp = &a.pairs[a.vals[iw].u.off + j];
                mr_copy_str(sd->weight_ids[sd->weight_count], SH_RULES_ID_MAX, a.strs + wp->key_off, wp->key_len);
                sd->weight_vals[sd->weight_count] = mrj_num(&a.vals[wp->val_idx], 1.0);
                sd->weight_count++;
            }
        }
    }

    uint32_t td_idx = mrj_get_idx(&a, root, "tacticDraft");
    if (td_idx != UINT32_MAX && a.vals[td_idx].type == MRJ_OBJ) {
        ShSpTacticDraftSpec *td = &cat->sp.tactic_draft;
        memset(td, 0, sizeof(*td));
        td->valid = true;
        td->ally_only = true;
        uint32_t rds = mrj_get_idx(&a, td_idx, "rounds");
        if (rds != UINT32_MAX && a.vals[rds].type == MRJ_ARR) {
            for (uint32_t i = 0; i < a.vals[rds].len && td->round_count < 8; i++) {
                td->rounds[td->round_count++] = mrj_int(&a.vals[a.elems[a.vals[rds].u.off + i]], 11);
            }
        }
        uint32_t wt = mrj_get_idx(&a, td_idx, "weights");
        if (wt != UINT32_MAX && a.vals[wt].type == MRJ_OBJ) {
            for (uint32_t j = 0; j < a.vals[wt].len && td->weight_count < 32; j++) {
                const MrJPair *wp = &a.pairs[a.vals[wt].u.off + j];
                mr_copy_str(td->weight_ids[td->weight_count], SH_RULES_ID_MAX, a.strs + wp->key_off, wp->key_len);
                td->weight_vals[td->weight_count] = mrj_num(&a.vals[wp->val_idx], 1.0);
                td->weight_count++;
            }
        }
    }

    /* bountyDrafts */
    uint32_t bds = mrj_get_idx(&a, root, "bountyDrafts");
    if (bds != UINT32_MAX && a.vals[bds].type == MRJ_OBJ) {
        static const char *kKinds[3] = { "initial", "boss", "hunter" };
        for (int32_t k = 0; k < 3; k++) {
            uint32_t ki = mrj_get_idx(&a, bds, kKinds[k]);
            if (ki == UINT32_MAX || a.vals[ki].type != MRJ_OBJ) continue;
            ShSpBountyDraftSpec *spec = &cat->sp.bounty_drafts[k];
            memset(spec, 0, sizeof(*spec));
            spec->valid = true;
            spec->pick_by_seen = strcmp(mrj_str(&a, mrj_get(&a, ki, "pick"), "slot"), "seen") == 0;
            spec->count = mrj_int(mrj_get(&a, ki, "count"), 6);
            spec->slots = mrj_int(mrj_get(&a, ki, "slots"), 0);
            uint32_t grp = mrj_get_idx(&a, ki, "groups");
            if (grp != UINT32_MAX && a.vals[grp].type == MRJ_ARR) {
                for (uint32_t g = 0; g < a.vals[grp].len && spec->group_count < SH_SP_MAX_BOUNTY_GROUPS; g++) {
                    uint32_t gi = a.elems[a.vals[grp].u.off + g];
                    if (a.vals[gi].type != MRJ_OBJ) continue;
                    ShSpBountyGroup *bg = &spec->groups[spec->group_count++];
                    bg->open_count = mrj_int(mrj_get(&a, gi, "open"), 0);
                    uint32_t seen = mrj_get_idx(&a, gi, "seen");
                    bg->seen_count = (seen != UINT32_MAX && a.vals[seen].type == MRJ_ARR) ? (int32_t)a.vals[seen].len : 1;
                    uint32_t cids = mrj_get_idx(&a, gi, "cards");
                    uint32_t cwts = mrj_get_idx(&a, gi, "weights");
                    if (cids != UINT32_MAX && a.vals[cids].type == MRJ_ARR) {
                        for (uint32_t c = 0; c < a.vals[cids].len && bg->card_count < SH_SP_MAX_BOUNTY_GROUP_CARDS; c++) {
                            mr_copy_cstr(bg->card_ids[bg->card_count], SH_RULES_ID_MAX,
                                         mrj_str(&a, &a.vals[a.elems[a.vals[cids].u.off + c]], ""));
                            double w = 1.0;
                            if (cwts != UINT32_MAX && a.vals[cwts].type == MRJ_ARR && c < a.vals[cwts].len) {
                                w = mrj_num(&a.vals[a.elems[a.vals[cwts].u.off + c]], 1.0);
                            }
                            bg->weights[bg->card_count] = w > 0.0 ? w : 1.0;
                            bg->card_count++;
                        }
                    }
                }
            }
        }
    }

    mrj_free(&a);
    if (has_eff) mrj_free(&eff_a);
}

static void mr_parse_stats_obj(const MrJArena *a, uint32_t si, ShUnitStatsLite *st) {
    memset(st, 0, sizeof(*st));
    if (si == UINT32_MAX || a->vals[si].type != MRJ_OBJ) return;
    st->max_hp = mrj_num(mrj_get(a, si, "maxHp"), 0.0);
    st->atk = mrj_num(mrj_get(a, si, "atk"), 0.0);
    st->def = mrj_num(mrj_get(a, si, "def"), 0.0);
    st->res = mrj_num(mrj_get(a, si, "res"), 0.0);
    st->bat = mrj_num(mrj_get(a, si, "bat"), 0.0);
    st->aspd = mrj_num(mrj_get(a, si, "aspd"), 0.0);
    st->move_speed = mrj_num(mrj_get(a, si, "moveSpeed"), 0.0);
    st->respawn_time = mrj_num(mrj_get(a, si, "respawnTime"), 0.0);
    st->sp_recovery = mrj_num(mrj_get(a, si, "spRecovery"), 0.0);
    st->cost = mrj_int(mrj_get(a, si, "cost"), 0);
    st->block_cnt = mrj_int(mrj_get(a, si, "blockCnt"), 0);
}

static void mr_load_backups_json(ShMatchRulesCatalog *cat, const char *dir) {
    char path[512];
    snprintf(path, sizeof(path), "%s/backups.json", dir);
    MrJArena a; uint32_t root = 0;
    if (!mrj_load_file(path, &a, &root) || a.vals[root].type != MRJ_OBJ) return;
    memset(&cat->diy, 0, sizeof(cat->diy));

    /* diy section */
    uint32_t diy = mrj_get_idx(&a, root, "diy");
    if (diy != UINT32_MAX && a.vals[diy].type == MRJ_OBJ) {
        uint32_t slots = mrj_get_idx(&a, diy, "slots");
        if (slots != UINT32_MAX && a.vals[slots].type == MRJ_OBJ) {
            const MrJVal *so = &a.vals[slots];
            for (uint32_t i = 0; i < so->len && cat->diy.slot_count < SH_DIY_MAX_SLOTS; i++) {
                const MrJPair *pr = &a.pairs[so->u.off + i];
                uint32_t vi = pr->val_idx;
                ShDiySlotDef *sd = &cat->diy.slots[cat->diy.slot_count++];
                mr_copy_str(sd->base_id, sizeof(sd->base_id), a.strs + pr->key_off, pr->key_len);
                mr_copy_cstr(sd->golden_id, sizeof(sd->golden_id), mrj_str(&a, mrj_get(&a, vi, "goldenId"), ""));
                sd->tier = mrj_int(mrj_get(&a, vi, "tier"), 5);
                sd->shop_level = mrj_int(mrj_get(&a, vi, "shopLevel"), sd->tier);
            }
        }
        uint32_t protos = mrj_get_idx(&a, diy, "prototypes");
        if (protos != UINT32_MAX && a.vals[protos].type == MRJ_OBJ) {
            uint32_t p5 = mrj_get_idx(&a, protos, "5");
            if (p5 != UINT32_MAX && a.vals[p5].type == MRJ_ARR) {
                for (uint32_t i = 0; i < a.vals[p5].len && cat->diy.proto_t5_count < SH_DIY_MAX_PROTOS; i++) {
                    mr_copy_cstr(cat->diy.proto_t5[cat->diy.proto_t5_count++], SH_RULES_ID_MAX,
                                 mrj_str(&a, &a.vals[a.elems[a.vals[p5].u.off + i]], ""));
                }
            }
            uint32_t p6 = mrj_get_idx(&a, protos, "6");
            if (p6 != UINT32_MAX && a.vals[p6].type == MRJ_ARR) {
                for (uint32_t i = 0; i < a.vals[p6].len && cat->diy.proto_t6_count < SH_DIY_MAX_PROTOS; i++) {
                    mr_copy_cstr(cat->diy.proto_t6[cat->diy.proto_t6_count++], SH_RULES_ID_MAX,
                                 mrj_str(&a, &a.vals[a.elems[a.vals[p6].u.off + i]], ""));
                }
            }
        }
        uint32_t locked = mrj_get_idx(&a, diy, "locked");
        if (locked != UINT32_MAX && a.vals[locked].type == MRJ_OBJ) {
            static const struct { const char *k; int32_t tier; } kT[2] = { { "5", 5 }, { "6", 6 } };
            for (int32_t t = 0; t < 2; t++) {
                uint32_t ti = mrj_get_idx(&a, locked, kT[t].k);
                if (ti == UINT32_MAX || a.vals[ti].type != MRJ_OBJ) continue;
                const MrJVal *to = &a.vals[ti];
                for (uint32_t i = 0; i < to->len && cat->diy.locked_count < SH_DIY_MAX_PROTOS * 2; i++) {
                    const MrJPair *pr = &a.pairs[to->u.off + i];
                    ShDiyLockedSel *ls = &cat->diy.locked[cat->diy.locked_count++];
                    mr_copy_str(ls->char_id, sizeof(ls->char_id), a.strs + pr->key_off, pr->key_len);
                    ls->tier = kT[t].tier;
                    ls->skill_index = mrj_int(mrj_get(&a, pr->val_idx, "skillIndex"), 0);
                    mr_copy_cstr(ls->uni_equip_id, sizeof(ls->uni_equip_id),
                                 mrj_str(&a, mrj_get(&a, pr->val_idx, "uniEquipId"), ""));
                }
            }
        }
        uint32_t opool = mrj_get_idx(&a, diy, "ownedPool");
        if (opool != UINT32_MAX && a.vals[opool].type == MRJ_ARR) {
            for (uint32_t i = 0; i < a.vals[opool].len && cat->diy.owned_pool_count < SH_DIY_MAX_OWNED_POOL; i++) {
                mr_copy_cstr(cat->diy.owned_pool[cat->diy.owned_pool_count++], SH_RULES_ID_MAX,
                             mrj_str(&a, &a.vals[a.elems[a.vals[opool].u.off + i]], ""));
            }
        }
        uint32_t excl = mrj_get_idx(&a, diy, "excluded");
        if (excl != UINT32_MAX && a.vals[excl].type == MRJ_ARR) {
            for (uint32_t i = 0; i < a.vals[excl].len && cat->diy.excluded_collab_count < SH_DIY_MAX_EXCLUDED; i++) {
                mr_copy_cstr(cat->diy.excluded_collab[cat->diy.excluded_collab_count++], SH_RULES_ID_MAX,
                             mrj_str(&a, &a.vals[a.elems[a.vals[excl].u.off + i]], ""));
            }
        }
        uint32_t ops = mrj_get_idx(&a, diy, "operators");
        if (ops != UINT32_MAX && a.vals[ops].type == MRJ_OBJ) {
            const MrJVal *oo = &a.vals[ops];
            for (uint32_t i = 0; i < oo->len && cat->diy.operator_count < SH_DIY_MAX_OPERATORS; i++) {
                const MrJPair *pr = &a.pairs[oo->u.off + i];
                uint32_t vi = pr->val_idx;
                ShDiyOperatorDef *op = &cat->diy.operators[cat->diy.operator_count++];
                mr_copy_str(op->char_id, sizeof(op->char_id), a.strs + pr->key_off, pr->key_len);
                mr_copy_cstr(op->name, sizeof(op->name), mrj_str(&a, mrj_get(&a, vi, "name"), op->char_id));
                op->rarity = mrj_int(mrj_get(&a, vi, "rarity"), 6);
                uint32_t bs = mrj_get_idx(&a, vi, "bonds");
                if (bs != UINT32_MAX && a.vals[bs].type == MRJ_ARR) {
                    for (uint32_t j = 0; j < a.vals[bs].len && op->bond_count < 4; j++) {
                        mr_copy_cstr(op->bond_ids[op->bond_count++], 32,
                                     mrj_str(&a, &a.vals[a.elems[a.vals[bs].u.off + j]], ""));
                    }
                }
            }
        }
    }

    /* units section */
    uint32_t units = mrj_get_idx(&a, root, "units");
    if (units != UINT32_MAX && a.vals[units].type == MRJ_OBJ) {
        const MrJVal *uo = &a.vals[units];
        for (uint32_t i = 0; i < uo->len && cat->diy.unit_count < SH_DIY_MAX_UNITS; i++) {
            const MrJPair *pr = &a.pairs[uo->u.off + i];
            uint32_t vi = pr->val_idx;
            if (a.vals[vi].type != MRJ_OBJ) continue;
            ShBackupUnitDef *u = &cat->diy.units[cat->diy.unit_count++];
            memset(u, 0, sizeof(*u));
            mr_copy_cstr(u->char_id, sizeof(u->char_id), mrj_str(&a, mrj_get(&a, vi, "charId"), a.strs + pr->key_off));
            mr_copy_cstr(u->name, sizeof(u->name), mrj_str(&a, mrj_get(&a, vi, "name"), u->char_id));
            mr_copy_cstr(u->profession, sizeof(u->profession), mrj_str(&a, mrj_get(&a, vi, "profession"), ""));
            mr_copy_cstr(u->sub_profession, sizeof(u->sub_profession), mrj_str(&a, mrj_get(&a, vi, "subProfessionId"), ""));
            mr_copy_cstr(u->position, sizeof(u->position), mrj_str(&a, mrj_get(&a, vi, "position"), "MELEE"));
            u->rarity = mrj_int(mrj_get(&a, vi, "rarity"), 6);
            uint32_t forms = mrj_get_idx(&a, vi, "forms");
            if (forms != UINT32_MAX && a.vals[forms].type == MRJ_OBJ) {
                const MrJVal *fo = &a.vals[forms];
                for (uint32_t j = 0; j < fo->len && u->form_count < SH_DIY_MAX_FORMS_PER_UNIT; j++) {
                    const MrJPair *fp = &a.pairs[fo->u.off + j];
                    uint32_t fi = fp->val_idx;
                    if (a.vals[fi].type != MRJ_OBJ) continue;
                    ShBackupFormDef *fm = &u->forms[u->form_count++];
                    mr_copy_str(fm->status_key, sizeof(fm->status_key), a.strs + fp->key_off, fp->key_len);
                    mr_parse_stats_obj(&a, mrj_get_idx(&a, fi, "stats"), &fm->stats);
                    mr_copy_cstr(fm->dmg_type, sizeof(fm->dmg_type), mrj_str(&a, mrj_get(&a, fi, "dmgType"), "PHYS"));
                    fm->can_hit_fly = mrj_bool(mrj_get(&a, fi, "canHitFly"), false);
                    fm->place_on_ranged = mrj_bool(mrj_get(&a, fi, "placeOnRanged"), false);
                    uint32_t sks = mrj_get_idx(&a, fi, "skills");
                    if (sks != UINT32_MAX && a.vals[sks].type == MRJ_ARR) {
                        for (uint32_t k = 0; k < a.vals[sks].len && fm->skill_count < SH_DIY_MAX_SKILLS_PER_FORM; k++) {
                            uint32_t ski = a.elems[a.vals[sks].u.off + k];
                            ShBackupSkillDef *sk = &fm->skills[fm->skill_count++];
                            sk->index = mrj_int(mrj_get(&a, ski, "index"), (int32_t)k);
                            mr_copy_cstr(sk->name, sizeof(sk->name), mrj_str(&a, mrj_get(&a, ski, "name"), ""));
                            mr_copy_cstr(sk->override_token_key, sizeof(sk->override_token_key),
                                         mrj_str(&a, mrj_get(&a, ski, "overrideTokenKey"), ""));
                        }
                    }
                    uint32_t mods = mrj_get_idx(&a, fi, "modules");
                    if (mods != UINT32_MAX && a.vals[mods].type == MRJ_ARR) {
                        for (uint32_t k = 0; k < a.vals[mods].len && fm->module_count < SH_DIY_MAX_MODS_PER_FORM; k++) {
                            uint32_t mi = a.elems[a.vals[mods].u.off + k];
                            ShBackupModuleDef *md = &fm->modules[fm->module_count++];
                            mr_copy_cstr(md->uni_equip_id, sizeof(md->uni_equip_id),
                                         mrj_str(&a, mrj_get(&a, mi, "uniEquipId"), ""));
                            mr_copy_cstr(md->type_name, sizeof(md->type_name),
                                         mrj_str(&a, mrj_get(&a, mi, "typeName"), ""));
                            mr_parse_stats_obj(&a, mrj_get_idx(&a, mi, "attr"), &md->attr_delta);
                        }
                    }
                    uint32_t tks = mrj_get_idx(&a, fi, "tokens");
                    if (tks != UINT32_MAX && a.vals[tks].type == MRJ_ARR) {
                        for (uint32_t k = 0; k < a.vals[tks].len && fm->token_count < SH_DIY_MAX_TOKENS_PER_FORM; k++) {
                            mr_copy_cstr(fm->tokens[fm->token_count++], SH_RULES_ID_MAX,
                                         mrj_str(&a, &a.vals[a.elems[a.vals[tks].u.off + k]], ""));
                        }
                    }
                }
            }
        }
    }
    mrj_free(&a);
}

SH_API ShMatchRulesCatalog *sh_match_rules_catalog_create_default(void) {
    ShMatchRulesCatalog *cat = (ShMatchRulesCatalog *)calloc(1, sizeof(ShMatchRulesCatalog));
    if (!cat) return NULL;
    mr_populate_defaults(cat);
    return cat;
}

SH_API ShMatchRulesCatalog *sh_match_rules_catalog_load_dir(const char *data_dir) {
    ShMatchRulesCatalog *cat = sh_match_rules_catalog_create_default();
    if (!cat) return NULL;
    if (!data_dir || !*data_dir) return cat;
    mr_load_bands_json(cat, data_dir);
    mr_load_items_json(cat, data_dir);
    mr_load_garrisons_json(cat, data_dir);
    mr_load_bonds_json(cat, data_dir);
    mr_load_bosses_and_enemies_json(cat, data_dir);
    mr_load_chess_json(cat, data_dir);
    mr_load_choices_and_effects_json(cat, data_dir);
    mr_load_backups_json(cat, data_dir);
    return cat;
}

SH_API void sh_match_rules_catalog_destroy(ShMatchRulesCatalog *cat) {
    free(cat);
}

/* =========================================================================
 * Runtime Lifecycle, Counters, Layer & Match Mutation Helpers
 * ========================================================================= */

static bool mr_valid_seat(const ShMatchRulesRuntime *rt, int32_t seat) {
    if (!rt || !rt->match) return false;
    return seat >= 0 && seat < rt->match->num_players && seat < SH_MAX_PLAYER_CAPACITY;
}

static ShMatchUnit *mr_find_unit_loc(ShMatchPlayer *pl, uint32_t uid, int32_t *out_area, int32_t *out_idx) {
    if (!pl || uid == 0) return NULL;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (pl->board[i].active && pl->board[i].uid == uid) {
            if (out_area) *out_area = 0; /* board */
            if (out_idx) *out_idx = i;
            return &pl->board[i];
        }
    }
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (pl->hand[i].active && pl->hand[i].uid == uid) {
            if (out_area) *out_area = 1; /* hand */
            if (out_idx) *out_idx = i;
            return &pl->hand[i];
        }
    }
    for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) {
        if (pl->bench[i].active && pl->bench[i].uid == uid) {
            if (out_area) *out_area = 2; /* temp/bench */
            if (out_idx) *out_idx = i;
            return &pl->bench[i];
        }
    }
    return NULL;
}

static ShMatchUnit *mr_board_unit_at(ShMatchPlayer *pl, int32_t r, int32_t c) {
    if (!pl) return NULL;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (pl->board[i].active && pl->board[i].kind == SH_PIECE_CHESS &&
            pl->board[i].r == r && pl->board[i].c == c) {
            return &pl->board[i];
        }
    }
    return NULL;
}

static ShMatchUnit *mr_front_or_behind(ShMatchPlayer *pl, const ShMatchUnit *me, int32_t steps) {
    if (!pl || !me || me->r < 0) return NULL;
    int32_t dr = 0, dc = 0;
    switch (me->dir) {
        case SH_DIR_UP:    dr =  steps; break;
        case SH_DIR_DOWN:  dr = -steps; break;
        case SH_DIR_LEFT:  dc = -steps; break;
        case SH_DIR_RIGHT:
        default:           dc =  steps; break;
    }
    return mr_board_unit_at(pl, me->r + dr, me->c + dc);
}

static const ShChessRuleDef *mr_chess_of_match_idx(const ShMatchRulesRuntime *rt, int32_t match_chess_idx) {
    if (!rt || !rt->catalog || match_chess_idx < 0 || match_chess_idx >= SH_MAX_CHESS_DEFS) return NULL;
    int16_t ci = rt->chess_idx_to_cat[match_chess_idx];
    if (ci >= 0 && ci < rt->catalog->chess_count) return &rt->catalog->chess[ci];
    if ((!rt->match || !rt->match->catalog) && match_chess_idx < rt->catalog->chess_count) {
        return &rt->catalog->chess[match_chess_idx];
    }
    return NULL;
}

static const ShItemRuleDef *mr_item_of_match_idx(const ShMatchRulesRuntime *rt, int32_t match_item_idx) {
    if (!rt || !rt->catalog || match_item_idx < 0 || match_item_idx >= SH_MAX_ITEM_DEFS) return NULL;
    int16_t ii = rt->item_idx_to_cat[match_item_idx];
    if (ii >= 0 && ii < rt->catalog->item_count) return &rt->catalog->items[ii];
    if (match_item_idx < rt->catalog->item_count) return &rt->catalog->items[match_item_idx];
    return NULL;
}

static int32_t mr_match_chess_idx_for_id(const ShMatchRulesRuntime *rt, const char *chess_id) {
    if (!rt || !rt->catalog || !chess_id) return -1;
    int32_t ci = sh_rules_find_chess(rt->catalog, chess_id);
    if (ci < 0) return -1;
    if (rt->cat_to_chess_idx[ci] >= 0) return rt->cat_to_chess_idx[ci];
    if (rt->match && rt->match->catalog && ci < rt->match->catalog->num_chess) return ci;
    return ci < SH_MAX_CHESS_DEFS ? ci : 0;
}

static int32_t mr_match_item_idx_for_id(const ShMatchRulesRuntime *rt, const char *item_id) {
    if (!rt || !rt->catalog || !item_id) return -1;
    int32_t ii = sh_rules_find_item(rt->catalog, item_id);
    if (ii < 0) return -1;
    if (rt->cat_to_item_idx[ii] >= 0) return rt->cat_to_item_idx[ii];
    return ii < SH_MAX_ITEM_DEFS ? ii : 0;
}

static bool mr_chess_has_bond(const ShMatchRulesRuntime *rt, int32_t match_chess_idx, const char *bond_id) {
    if (!rt || !bond_id || !*bond_id) return false;
    const ShChessRuleDef *c = mr_chess_of_match_idx(rt, match_chess_idx);
    if (c) {
        for (int32_t i = 0; i < c->bond_count; i++) {
            if (strcmp(c->bond_ids[i], bond_id) == 0) return true;
        }
    }
    if (rt->match && rt->match->catalog && match_chess_idx >= 0 && match_chess_idx < rt->match->catalog->num_chess) {
        int32_t bi = sh_rules_find_bond(rt->catalog, bond_id);
        if (bi >= 0) {
            const ShChessDef *mc = &rt->match->catalog->chess[match_chess_idx];
            for (int32_t i = 0; i < mc->bond_count; i++) {
                if ((int32_t)mc->bonds[i] == bi) return true;
            }
        }
    }
    return false;
}

static int32_t mr_piece_bonds(const ShMatchRulesRuntime *rt, int32_t seat, const ShMatchUnit *u,
                              int32_t *out_bonds, int32_t max_out) {
    if (!rt || !rt->catalog || !u || max_out <= 0) return 0;
    int32_t n = 0;
    const ShChessRuleDef *c = mr_chess_of_match_idx(rt, u->chess_idx);
    if (c) {
        bool diy_resolved = false;
        if (c->is_diy && mr_valid_seat(rt, seat) && rt->seats[seat].diy.pick_count > 0) {
            const char *slot_key = c->base_id[0] ? c->base_id : c->chess_id;
            const ShDiyLoadout *dl = &rt->seats[seat].diy;
            for (int32_t pi = 0; pi < dl->pick_count; pi++) {
                if (strcmp(dl->picks[pi].slot_key, slot_key) == 0 ||
                    strcmp(dl->picks[pi].slot_key, c->chess_id) == 0) {
                    ShResolvedUnitRecord rec;
                    if (sh_diy_compose_record(rt->catalog, slot_key, &dl->picks[pi], u->star >= 2, &rec)) {
                        for (int32_t i = 0; i < rec.bond_count && n < max_out; i++) {
                            int32_t bi = sh_rules_find_bond(rt->catalog, rec.bond_ids[i]);
                            if (bi >= 0) {
                                bool dup = false;
                                for (int32_t k = 0; k < n; k++) if (out_bonds[k] == bi) dup = true;
                                if (!dup) out_bonds[n++] = bi;
                            }
                        }
                        diy_resolved = true;
                    }
                    break;
                }
            }
        }
        if (!diy_resolved) {
            for (int32_t i = 0; i < c->bond_count && n < max_out; i++) {
                int32_t bi = sh_rules_find_bond(rt->catalog, c->bond_ids[i]);
                if (bi >= 0) {
                    bool dup = false;
                    for (int32_t k = 0; k < n; k++) if (out_bonds[k] == bi) dup = true;
                    if (!dup) out_bonds[n++] = bi;
                }
            }
        }
    } else if (rt->match && rt->match->catalog && u->chess_idx >= 0 && u->chess_idx < rt->match->catalog->num_chess) {
        const ShChessDef *mc = &rt->match->catalog->chess[u->chess_idx];
        for (int32_t i = 0; i < mc->bond_count && n < max_out; i++) {
            int32_t bi = (int32_t)mc->bonds[i];
            if (bi >= 0 && bi < rt->catalog->bond_count) out_bonds[n++] = bi;
        }
    }
    if (u->item_count > 0) {
        const char *iids[SH_MATCH_MAX_EQUIP];
        int32_t ic = 0;
        for (int32_t i = 0; i < u->item_count && i < SH_MATCH_MAX_EQUIP; i++) {
            const ShItemRuleDef *it = mr_item_of_match_idx(rt, u->items[i]);
            if (it) iids[ic++] = it->id;
        }
        int32_t granted[8];
        bool plus = mr_valid_seat(rt, seat) && rt->seats[seat].morph_pairing_plus;
        int32_t gn = sh_item_morph_granted_bonds(rt->catalog, iids, ic, plus, granted, 8);
        for (int32_t i = 0; i < gn && n < max_out; i++) {
            bool dup = false;
            for (int32_t k = 0; k < n; k++) if (out_bonds[k] == granted[i]) dup = true;
            if (!dup) out_bonds[n++] = granted[i];
        }
    }
    return n;
}

static ShMatchUnit *mr_grant_chess(ShMatchRulesRuntime *rt, int32_t seat, int32_t match_chess_idx, bool golden) {
    if (!mr_valid_seat(rt, seat) || match_chess_idx < 0) return NULL;
    ShMatchPlayer *pl = &rt->match->players[seat];
    if (pl->eliminated) return NULL;
    ShMatchUnit *dst = NULL;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (!pl->hand[i].active) { dst = &pl->hand[i]; break; }
    }
    if (!dst) {
        for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) {
            if (!pl->bench[i].active) { dst = &pl->bench[i]; break; }
        }
    }
    if (!dst) return NULL;
    memset(dst, 0, sizeof(*dst));
    dst->uid = ++rt->match->next_uid;
    dst->chess_idx = (int16_t)match_chess_idx;
    for (int32_t k = 0; k < SH_MATCH_MAX_EQUIP; k++) dst->items[k] = -1;
    dst->r = -1; dst->c = -1;
    dst->star = golden ? 2 : 1;
    dst->dir = SH_DIR_RIGHT;
    dst->pool_copies = golden ? 3 : 1;
    dst->kind = SH_PIECE_CHESS;
    dst->active = 1;
    rt->seats[seat].round_gained_chess++;
    return dst;
}

static ShMatchUnit *mr_grant_item(ShMatchRulesRuntime *rt, int32_t seat, const char *item_id) {
    if (!mr_valid_seat(rt, seat) || !item_id) return NULL;
    ShMatchPlayer *pl = &rt->match->players[seat];
    if (pl->eliminated) return NULL;
    int32_t midx = mr_match_item_idx_for_id(rt, item_id);
    if (midx < 0) return NULL;
    ShMatchUnit *dst = NULL;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (!pl->hand[i].active) { dst = &pl->hand[i]; break; }
    }
    if (!dst) {
        for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) {
            if (!pl->bench[i].active) { dst = &pl->bench[i]; break; }
        }
    }
    if (!dst) return NULL;
    memset(dst, 0, sizeof(*dst));
    dst->uid = ++rt->match->next_uid;
    dst->chess_idx = (int16_t)midx;
    for (int32_t k = 0; k < SH_MATCH_MAX_EQUIP; k++) dst->items[k] = -1;
    dst->r = -1; dst->c = -1;
    dst->star = mr_ends_with(item_id, "_b") ? 2 : 1;
    dst->kind = SH_PIECE_ITEM;
    dst->active = 1;
    if (midx < rt->match->item_pool.num_items) {
        sh_item_pool_on_add(&rt->match->item_pool, midx);
    }
    return dst;
}

static int32_t mr_roll_chess_filtered(ShMatchRulesRuntime *rt, int32_t max_tier, int32_t exact_tier,
                                      const char *bond_id, int32_t exclude_idx) {
    if (!rt || !rt->match) return -1;
    int32_t n = rt->match->catalog ? rt->match->catalog->num_chess : rt->catalog->chess_count;
    if (n > SH_MAX_CHESS_DEFS) n = SH_MAX_CHESS_DEFS;
    int32_t cands[SH_MAX_CHESS_DEFS];
    int32_t cnt = 0;
    for (int32_t i = 0; i < n; i++) {
        if (i == exclude_idx) continue;
        int32_t tier = 1;
        if (rt->match->catalog && i < rt->match->catalog->num_chess) {
            tier = rt->match->catalog->chess[i].tier;
        } else {
            const ShChessRuleDef *c = mr_chess_of_match_idx(rt, i);
            if (!c || c->is_golden || c->is_diy) continue;
            tier = c->tier;
        }
        if (exact_tier > 0 && tier != exact_tier) continue;
        if (exact_tier <= 0 && max_tier > 0 && tier > max_tier) continue;
        if (bond_id && *bond_id && !mr_chess_has_bond(rt, i, bond_id)) continue;
        cands[cnt++] = i;
    }
    if (cnt == 0) return -1;
    return cands[sh_rng_int(&rt->rng_meta, cnt)];
}

static const char *mr_roll_item_by_tier(ShMatchRulesRuntime *rt, int32_t lo, int32_t hi,
                                        const char *const *exclude, int32_t excl_cnt) {
    if (!rt || !rt->catalog) return NULL;
    const char *cands[SH_RULES_MAX_ITEMS];
    int32_t cnt = 0;
    for (int32_t i = 0; i < rt->catalog->item_count; i++) {
        const ShItemRuleDef *it = &rt->catalog->items[i];
        if (it->is_golden || it->hide_in_shop || strcmp(it->item_type, "EQUIP") != 0) continue;
        if (it->tier < lo || it->tier > hi) continue;
        bool skip = false;
        for (int32_t j = 0; j < excl_cnt; j++) {
            if (exclude[j] && strcmp(exclude[j], it->id) == 0) { skip = true; break; }
        }
        if (!skip) cands[cnt++] = it->id;
    }
    if (cnt == 0) return NULL;
    return cands[sh_rng_int(&rt->rng_meta, cnt)];
}

static const char *mr_roll_pool_item(ShMatchRulesRuntime *rt, const char *pool_id, int32_t shop_level,
                                     bool golden_weights, const char *const *exclude, int32_t excl_cnt) {
    if (!rt || !rt->catalog) return NULL;
    int32_t pi = sh_rules_find_pool(rt->catalog, pool_id);
    if (pi < 0) return mr_roll_item_by_tier(rt, 1, shop_level > 0 ? shop_level : 6, exclude, excl_cnt);
    const ShSpPoolDef *pl = &rt->catalog->sp.pools[pi];
    if (pl->kind != 2) return NULL;
    if (pl->item_count > 0) {
        const char *ids[SH_SP_MAX_POOL_ITEMS + 8];
        double ws[SH_SP_MAX_POOL_ITEMS + 8];
        int32_t n = 0;
        for (int32_t i = 0; i < pl->item_count; i++) {
            bool skip = false;
            for (int32_t j = 0; j < excl_cnt; j++) {
                if (exclude[j] && strcmp(exclude[j], pl->items[i]) == 0) { skip = true; break; }
            }
            if (skip) continue;
            ids[n] = pl->items[i];
            ws[n] = (golden_weights && pl->has_golden_weights) ? pl->golden_weights[i] : pl->weights[i];
            if (!(ws[n] > 0.0)) ws[n] = 1.0;
            n++;
        }
        for (int32_t i = 0; i < pl->also_count && n < SH_SP_MAX_POOL_ITEMS + 8; i++) {
            bool skip = false;
            for (int32_t j = 0; j < excl_cnt; j++) {
                if (exclude[j] && strcmp(exclude[j], pl->also[i]) == 0) { skip = true; break; }
            }
            if (!skip) { ids[n] = pl->also[i]; ws[n] = 1.0; n++; }
        }
        int32_t pick = mr_weighted_pick(&rt->rng_meta, ws, n);
        return pick >= 0 ? ids[pick] : NULL;
    }
    int32_t lo = 1, hi = pl->max_tier_is_shop_level ? (shop_level > 0 ? shop_level : 6) : pl->max_tier;
    if (pl->tier_count > 0) {
        lo = pl->tiers[0]; hi = pl->tiers[pl->tier_count - 1];
    }
    const char *cands[SH_RULES_MAX_ITEMS];
    int32_t cnt = 0;
    for (int32_t i = 0; i < rt->catalog->item_count; i++) {
        const ShItemRuleDef *it = &rt->catalog->items[i];
        if (it->is_golden || it->hide_in_shop || strcmp(it->item_type, "EQUIP") != 0) continue;
        if (it->tier < lo || it->tier > hi) continue;
        bool skip = false;
        for (int32_t j = 0; j < excl_cnt; j++) {
            if (exclude[j] && strcmp(exclude[j], it->id) == 0) { skip = true; break; }
        }
        if (!skip) cands[cnt++] = it->id;
    }
    for (int32_t i = 0; i < pl->also_count && cnt < SH_RULES_MAX_ITEMS; i++) {
        bool skip = false;
        for (int32_t j = 0; j < excl_cnt; j++) {
            if (exclude[j] && strcmp(exclude[j], pl->also[i]) == 0) { skip = true; break; }
        }
        if (!skip) cands[cnt++] = pl->also[i];
    }
    if (cnt == 0) return NULL;
    return cands[sh_rng_int(&rt->rng_meta, cnt)];
}

static ShRuleEffectRef *mr_add_effect(ShMatchRulesRuntime *rt, int32_t seat, const char *key, const char *name,
                                      bool battle, bool after_elim) {
    if (!mr_valid_seat(rt, seat)) return NULL;
    ShRulesSeatState *st = &rt->seats[seat];
    if (st->effect_count >= SH_RULES_MAX_EFFECTS) return NULL;
    ShRuleEffectRef *e = &st->effects[st->effect_count++];
    memset(e, 0, sizeof(*e));
    e->id = ++rt->next_effect_uid;
    mr_copy_cstr(e->key, sizeof(e->key), key);
    mr_copy_cstr(e->name, sizeof(e->name), name);
    e->battle = battle;
    e->after_elimination = after_elim;
    e->target_seat = -1;
    e->ally_respawn_mul = 1.0;
    e->enemy_atk_mul = 1.0;
    e->enemy_hp_mul = 1.0;
    return e;
}

static void mr_remove_effect_idx(ShRulesSeatState *st, int32_t idx) {
    if (!st || idx < 0 || idx >= st->effect_count) return;
    for (int32_t i = idx; i + 1 < st->effect_count; i++) st->effects[i] = st->effects[i + 1];
    st->effect_count--;
}

static ShRuleOffer *mr_push_offer(ShMatchRulesRuntime *rt, int32_t seat, uint8_t kind, const char *source,
                                  const char *const *ids, int32_t count, int32_t picks, int32_t tier) {
    if (!mr_valid_seat(rt, seat) || count <= 0) return NULL;
    ShRulesSeatState *st = &rt->seats[seat];
    if (st->offer_count >= SH_RULES_MAX_OFFERS) return NULL;
    ShRuleOffer *o = &st->offers[st->offer_count++];
    memset(o, 0, sizeof(*o));
    o->kind = kind;
    mr_copy_cstr(o->source, sizeof(o->source), source ? source : "");
    o->count = count > SH_RULES_MAX_OFFER_CARDS ? SH_RULES_MAX_OFFER_CARDS : count;
    for (int32_t i = 0; i < o->count; i++) mr_copy_cstr(o->ids[i], SH_RULES_ID_MAX, ids[i]);
    o->picks_left = picks > 0 ? picks : 1;
    o->tier = tier;
    return o;
}

static ShPieceMetaState *mr_piece_meta_get(ShRulesSeatState *st, uint32_t uid, bool create) {
    if (!st || uid == 0) return NULL;
    for (int32_t i = 0; i < st->piece_meta_count; i++) {
        if (st->piece_meta[i].uid == uid) return &st->piece_meta[i];
    }
    if (!create || st->piece_meta_count >= (SH_MATCH_BOARD_SLOTS + SH_MATCH_HAND_SLOTS)) return NULL;
    ShPieceMetaState *pm = &st->piece_meta[st->piece_meta_count++];
    memset(pm, 0, sizeof(*pm));
    pm->uid = uid;
    pm->sell_price_override = -1;
    return pm;
}

SH_API ShMatchRulesRuntime *sh_match_rules_runtime_create(
    const ShMatchRulesCatalog *catalog,
    ShMatchState *match,
    uint32_t seed,
    const char *mode_id,
    const char *stage_id) {
    if (!catalog || !match) return NULL;
    ShMatchRulesRuntime *rt = (ShMatchRulesRuntime *)calloc(1, sizeof(ShMatchRulesRuntime));
    if (!rt) return NULL;
    rt->catalog = catalog;
    rt->match = match;
    sh_secret_from_seed(seed, &rt->secret);
    sh_rng_init(&rt->rng_draft, sh_secret_stream_seed(&rt->secret, "draft"));
    sh_rng_init(&rt->rng_meta, sh_secret_stream_seed(&rt->secret, "meta"));
    mr_copy_cstr(rt->mode_id, sizeof(rt->mode_id), mode_id ? mode_id : (match->num_players <= 1 ? "mode_single_hard" : "mode_multi_normal"));
    mr_copy_cstr(rt->stage_id, sizeof(rt->stage_id), stage_id ? stage_id : "act1autochess_m01");
    rt->is_solo = (match->num_players <= 1) || (strstr(rt->mode_id, "single") != NULL);
    for (int32_t i = 0; i < SH_MAX_CHESS_DEFS; i++) rt->chess_idx_to_cat[i] = -1;
    for (int32_t i = 0; i < SH_MAX_ITEM_DEFS; i++) rt->item_idx_to_cat[i] = -1;
    for (int32_t i = 0; i < SH_RULES_MAX_CHESS; i++) rt->cat_to_chess_idx[i] = -1;
    for (int32_t i = 0; i < SH_RULES_MAX_ITEMS; i++) rt->cat_to_item_idx[i] = -1;
    for (int32_t i = 0; i < SH_MAX_PLAYER_CAPACITY; i++) rt->sp.picks[i] = -1;
    for (int32_t i = 0; i < SH_SP_MAX_DRAFT_CARDS; i++) rt->sp.taken[i] = -1;
    return rt;
}

SH_API void sh_match_rules_runtime_destroy(ShMatchRulesRuntime *rt) {
    free(rt);
}

SH_API void sh_match_rules_bind_chess(ShMatchRulesRuntime *rt, int32_t match_chess_idx, const char *chess_id) {
    if (!rt || !rt->catalog || match_chess_idx < 0 || match_chess_idx >= SH_MAX_CHESS_DEFS) return;
    int32_t ci = sh_rules_find_chess(rt->catalog, chess_id);
    if (ci >= 0) {
        rt->chess_idx_to_cat[match_chess_idx] = (int16_t)ci;
        rt->cat_to_chess_idx[ci] = (int16_t)match_chess_idx;
    }
}

SH_API void sh_match_rules_bind_item(ShMatchRulesRuntime *rt, int32_t match_item_idx, const char *item_id) {
    if (!rt || !rt->catalog || match_item_idx < 0 || match_item_idx >= SH_MAX_ITEM_DEFS) return;
    int32_t ii = sh_rules_find_item(rt->catalog, item_id);
    if (ii >= 0) {
        rt->item_idx_to_cat[match_item_idx] = (int16_t)ii;
        rt->cat_to_item_idx[ii] = (int16_t)match_item_idx;
    }
}

SH_API bool sh_match_rules_set_band(ShMatchRulesRuntime *rt, int32_t seat, const char *band_id) {
    if (!mr_valid_seat(rt, seat) || !band_id) return false;
    int32_t bi = sh_rules_find_band(rt->catalog, band_id);
    if (bi < 0) return false;
    mr_copy_cstr(rt->seats[seat].band_id, sizeof(rt->seats[seat].band_id), band_id);
    rt->match->players[seat].hp = rt->catalog->bands[bi].total_hp;
    sh_band_sync_command(rt, seat);
    return true;
}

SH_API int32_t sh_rules_counter_get(const ShMatchRulesRuntime *rt, int32_t seat, const char *key) {
    if (!mr_valid_seat(rt, seat) || !key) return 0;
    const ShRulesSeatState *st = &rt->seats[seat];
    for (int32_t i = 0; i < st->counter_count; i++) {
        if (strcmp(st->counters[i].key, key) == 0) return st->counters[i].val;
    }
    return 0;
}

SH_API int32_t sh_rules_counter_set(ShMatchRulesRuntime *rt, int32_t seat, const char *key, int32_t val) {
    if (!mr_valid_seat(rt, seat) || !key) return 0;
    ShRulesSeatState *st = &rt->seats[seat];
    for (int32_t i = 0; i < st->counter_count; i++) {
        if (strcmp(st->counters[i].key, key) == 0) {
            st->counters[i].val = val;
            return val;
        }
    }
    if (st->counter_count >= SH_RULES_MAX_COUNTERS) return val;
    mr_copy_cstr(st->counters[st->counter_count].key, sizeof(st->counters[0].key), key);
    st->counters[st->counter_count].val = val;
    st->counter_count++;
    return val;
}

SH_API int32_t sh_rules_counter_inc(ShMatchRulesRuntime *rt, int32_t seat, const char *key, int32_t delta) {
    int32_t cur = sh_rules_counter_get(rt, seat, key);
    return sh_rules_counter_set(rt, seat, key, cur + delta);
}

static int32_t mr_round_counter(ShMatchRulesRuntime *rt, int32_t seat, const char *key) {
    char rkey[72];
    snprintf(rkey, sizeof(rkey), "%s:r", key);
    int32_t cur_r = rt->match->round;
    if (sh_rules_counter_get(rt, seat, rkey) != cur_r) {
        sh_rules_counter_set(rt, seat, rkey, cur_r);
        sh_rules_counter_set(rt, seat, key, 0);
    }
    return sh_rules_counter_get(rt, seat, key);
}

static int32_t mr_round_counter_bump(ShMatchRulesRuntime *rt, int32_t seat, const char *key, int32_t delta) {
    mr_round_counter(rt, seat, key);
    return sh_rules_counter_inc(rt, seat, key, delta);
}

SH_API int32_t sh_rules_add_layers(ShMatchRulesRuntime *rt, int32_t seat, const char *bond_id,
                                   int32_t delta, bool require_active) {
    if (!mr_valid_seat(rt, seat) || !bond_id || delta <= 0) return 0;
    int32_t bi = sh_rules_find_bond(rt->catalog, bond_id);
    if (bi < 0 || bi >= SH_RULES_MAX_BONDS) return 0;
    const ShBondRuleDef *b = &rt->catalog->bonds[bi];
    if (rt->catalog->regulation_layers && b->no_stack) return 0;
    ShRulesSeatState *st = &rt->seats[seat];
    bool is_active = (st->bond_active_mask & (UINT32_C(1) << (unsigned)bi)) != 0;
    if (require_active && !is_active) return 0;
    int32_t add = mr_layer_gain_room(st->layers[bi], delta, rt->layer_cap_off);
    if (add <= 0) return 0;
    st->layers[bi] += add;
    if (rt->dispatch_depth < SH_RULES_MAX_DISPATCH_DEPTH) {
        ShRuleEvent lev = { .round = rt->match->round, .bond_idx = bi };
        sh_match_rules_dispatch(rt, seat, SH_RHOOK_LAYERS, &lev);
    }
    return add;
}

/* =========================================================================
 * Section 1: Real SP_DRAFT (机变) System & Browser JSON Emitter
 * ========================================================================= */

SH_API int32_t sh_sp_bounty_battles(const ShSpBountyDef *b) {
    if (!b) return 1;
    if (b->multi_round || b->rounds >= 90) return SH_SP_MULTI_ROUND_BATTLES;
    if (b->rounds < 1) return 1;
    return b->rounds > 99 ? 99 : b->rounds;
}

static ShSpBountyPoolKind mr_bounty_draft_kind(int32_t round) {
    if (round < 8) return SH_SP_BOUNTY_INITIAL;
    if (round < 11) return SH_SP_BOUNTY_BOSS;
    return SH_SP_BOUNTY_HUNTER;
}

static bool mr_sp_item_available(const ShMatchRulesRuntime *rt, const char *item_id, int32_t seat) {
    (void)seat;
    if (!rt || !item_id) return false;
    int32_t midx = mr_match_item_idx_for_id(rt, item_id);
    if (midx >= 0 && midx < rt->match->item_pool.num_items) {
        return sh_item_pool_can_gain(&rt->match->item_pool, midx);
    }
    return sh_rules_find_item(rt->catalog, item_id) >= 0;
}

static bool mr_bond_live(const ShMatchRulesRuntime *rt, const char *bond_id) {
    if (!rt || !bond_id) return false;
    int32_t bi = sh_rules_find_bond(rt->catalog, bond_id);
    if (bi < 0) return false;
    if ((rt->static_inactive_bond_mask & (UINT32_C(1) << (unsigned)bi)) != 0) return false;
    if ((rt->match->disabled_bond_mask & (UINT32_C(1) << (unsigned)bi)) != 0) return false;
    return true;
}

static void mr_fill_bounty_card(const ShSpBountyDef *b, ShSpDraftCard *out) {
    memset(out, 0, sizeof(*out));
    out->family = SH_SP_FAMILY_BOUNTY;
    out->kind = SH_SP_CARD_BOUNTY;
    mr_copy_cstr(out->id, sizeof(out->id), b->effect_id);
    mr_copy_cstr(out->name, sizeof(out->name), b->name);
    mr_copy_cstr(out->desc, sizeof(out->desc), b->desc);
    mr_copy_cstr(out->desc_raw, sizeof(out->desc_raw), b->desc_raw[0] ? b->desc_raw : b->desc);
    out->tier = b->tier;
    out->coin = b->coin;
    out->payout = b->payout;
    out->rounds = sh_sp_bounty_battles(b);
    mr_copy_cstr(out->enemy_key, sizeof(out->enemy_key), b->enemy_key);
    out->count = b->count > 0 ? b->count : 1;
    out->picked_by = -1;
}

static void mr_fill_item_card(const ShItemRuleDef *it, ShSpFamily fam, ShSpDraftCard *out) {
    memset(out, 0, sizeof(*out));
    out->family = fam;
    out->kind = SH_SP_CARD_ITEM;
    mr_copy_cstr(out->id, sizeof(out->id), it->id);
    mr_copy_cstr(out->name, sizeof(out->name), it->name);
    mr_copy_cstr(out->desc, sizeof(out->desc), it->desc);
    out->tier = it->tier > 0 ? it->tier : 1;
    out->price = 0;
    out->picked_by = -1;
}

static void mr_fill_tactic_card(const ShSpTacticDef *t, ShSpDraftCard *out) {
    memset(out, 0, sizeof(*out));
    out->family = SH_SP_FAMILY_TACTIC;
    out->kind = SH_SP_CARD_TACTIC;
    mr_copy_cstr(out->id, sizeof(out->id), t->effect_id);
    mr_copy_cstr(out->name, sizeof(out->name), t->name);
    mr_copy_cstr(out->desc, sizeof(out->desc), t->desc);
    out->tier = 0;
    out->team = t->team;
    out->tactic_kind = t->tactic_kind;
    out->picked_by = -1;
}

static int32_t mr_build_bounty_cards(ShMatchRulesRuntime *rt, int32_t n, int8_t draft_kind_opt,
                                     int32_t round, ShSpDraftCard *out) {
    const ShSpDraftCatalog *sp = &rt->catalog->sp;
    ShSpBountyPoolKind kind = draft_kind_opt >= 0 ? (ShSpBountyPoolKind)draft_kind_opt : mr_bounty_draft_kind(round);
    int32_t elig[SH_SP_MAX_BOUNTY_CARDS];
    int32_t elig_cnt = 0;
    for (int32_t i = 0; i < sp->bounty_count; i++) {
        const ShSpBountyDef *b = &sp->bounties[i];
        if (!b->draft) continue;
        if (b->draft_pool >= 0 && b->draft_pool != (int8_t)kind) continue;
        if (!mr_has_enemy(rt->catalog, b->enemy_key)) continue;
        elig[elig_cnt++] = i;
    }
    if (elig_cnt == 0) {
        for (int32_t i = 0; i < sp->bounty_count; i++) {
            if (sp->bounties[i].payout != SH_SP_PAYOUT_PERFECT) elig[elig_cnt++] = i;
        }
    }
    int32_t chosen[SH_SP_MAX_DRAFT_CARDS];
    int32_t cnt = 0;
    const ShSpBountyDraftSpec *spec = &sp->bounty_drafts[kind];
    if (spec->valid && spec->group_count > 0) {
        int32_t gidx = -1;
        if (spec->pick_by_seen) {
            double gw[SH_SP_MAX_BOUNTY_GROUPS];
            for (int32_t g = 0; g < spec->group_count; g++) {
                gw[g] = spec->groups[g].seen_count > 0 ? (double)spec->groups[g].seen_count : 1.0;
            }
            gidx = mr_weighted_pick(&rt->rng_draft, gw, spec->group_count);
        } else {
            int32_t slots = spec->slots > spec->group_count ? spec->slots : spec->group_count;
            int32_t sl = slots > 0 ? sh_rng_int(&rt->rng_draft, slots) : 0;
            if (sl < spec->group_count) gidx = sl;
        }
        if (gidx >= 0) {
            const ShSpBountyGroup *grp = &spec->groups[gidx];
            int32_t gids[SH_SP_MAX_BOUNTY_GROUP_CARDS];
            double gws[SH_SP_MAX_BOUNTY_GROUP_CARDS];
            int32_t gn = 0;
            for (int32_t c = 0; c < grp->card_count; c++) {
                int32_t bi = sh_rules_find_bounty(rt->catalog, grp->card_ids[c]);
                if (bi >= 0 && sp->bounties[bi].draft) {
                    gids[gn] = bi;
                    gws[gn] = grp->weights[c] > 0.0 ? grp->weights[c] : 1.0;
                    gn++;
                }
            }
            while (cnt < n && gn > 0) {
                int32_t p = mr_weighted_pick(&rt->rng_draft, gws, gn);
                if (p < 0) break;
                chosen[cnt++] = gids[p];
                for (int32_t j = p; j + 1 < gn; j++) { gids[j] = gids[j + 1]; gws[j] = gws[j + 1]; }
                gn--;
            }
        }
    }
    if (cnt < n && elig_cnt > 0) {
        sh_rng_shuffle_i32(&rt->rng_draft, elig, elig_cnt);
        for (int32_t i = 0; i < elig_cnt && cnt < n; i++) {
            bool dup = false;
            for (int32_t k = 0; k < cnt; k++) if (chosen[k] == elig[i]) dup = true;
            if (!dup) chosen[cnt++] = elig[i];
        }
    }
    if (cnt > 1) sh_rng_shuffle_i32(&rt->rng_draft, chosen, cnt);
    for (int32_t i = 0; i < cnt; i++) mr_fill_bounty_card(&sp->bounties[chosen[i]], &out[i]);
    return cnt;
}

static int32_t mr_build_shop_or_supply_cards(ShMatchRulesRuntime *rt, ShSpFamily fam, int32_t n,
                                             int32_t lo, int32_t hi, int32_t round, ShSpDraftCard *out) {
    const ShMatchRulesCatalog *cat = rt->catalog;
    const ShSpShopDraftSpec *sd = &cat->sp.shop_draft;
    bool use_shop_spec = (fam == SH_SP_FAMILY_SHOP && sd->valid && sd->slot_count > 0);
    if (use_shop_spec && sd->round_count > 0) {
        bool rm = false;
        for (int32_t i = 0; i < sd->round_count; i++) if (sd->rounds[i] == round) rm = true;
        use_shop_spec = rm;
    }
    if (use_shop_spec) {
        int32_t cnt = 0;
        for (int32_t s = 0; s < sd->slot_count && cnt < SH_SP_MAX_DRAFT_CARDS; s++) {
            double kw[7];
            for (int32_t t = 1; t <= 6; t++) kw[t - 1] = sd->slots[s].tier_weight[t];
            kw[6] = sd->slots[s].coin_weight;
            int32_t pick = mr_weighted_pick(&rt->rng_draft, kw, 7);
            if (pick < 0) continue;
            int32_t item_idx = -1;
            if (pick == 6 && sd->coin_item_id[0] && mr_sp_item_available(rt, sd->coin_item_id, -1)) {
                item_idx = sh_rules_find_item(cat, sd->coin_item_id);
            } else {
                int32_t want_t = (pick == 6) ? 1 : (pick + 1);
                int32_t cands[SH_RULES_MAX_ITEMS];
                double cw[SH_RULES_MAX_ITEMS];
                int32_t cc = 0;
                for (int32_t t = want_t; t >= 1 && cc == 0; t--) {
                    for (int32_t i = 0; i < cat->item_count; i++) {
                        const ShItemRuleDef *it = &cat->items[i];
                        if (it->is_golden || it->hide_in_shop || strcmp(it->item_type, "EQUIP") != 0) continue;
                        if (it->tier != t || !mr_sp_item_available(rt, it->id, -1)) continue;
                        double w = 1.0;
                        for (int32_t j = 0; j < sd->weight_count; j++) {
                            if (strcmp(sd->weight_ids[j], it->id) == 0) { w = sd->weight_vals[j]; break; }
                        }
                        cands[cc] = i; cw[cc] = w; cc++;
                    }
                }
                int32_t ip = mr_weighted_pick(&rt->rng_draft, cw, cc);
                if (ip >= 0) item_idx = cands[ip];
            }
            if (item_idx >= 0) mr_fill_item_card(&cat->items[item_idx], fam, &out[cnt++]);
        }
        /* Shuffle slots */
        int32_t perm[SH_SP_MAX_DRAFT_CARDS];
        for (int32_t i = 0; i < cnt; i++) perm[i] = i;
        if (cnt > 1) sh_rng_shuffle_i32(&rt->rng_draft, perm, cnt);
        ShSpDraftCard tmp[SH_SP_MAX_DRAFT_CARDS];
        for (int32_t i = 0; i < cnt; i++) tmp[i] = out[perm[i]];
        int32_t take = cnt < n ? cnt : n;
        for (int32_t i = 0; i < take; i++) out[i] = tmp[i];
        return take;
    }

    int32_t cands[SH_RULES_MAX_ITEMS];
    int32_t cc = 0;
    for (int32_t i = 0; i < cat->item_count; i++) {
        const ShItemRuleDef *it = &cat->items[i];
        if (it->is_golden || it->hide_in_shop || strcmp(it->item_type, "EQUIP") != 0) continue;
        if (fam == SH_SP_FAMILY_SUPPLY && (it->tier < lo || it->tier > hi)) continue;
        if (!mr_sp_item_available(rt, it->id, -1)) continue;
        cands[cc++] = i;
    }
    if (cc == 0) {
        for (int32_t i = 0; i < cat->item_count; i++) {
            const ShItemRuleDef *it = &cat->items[i];
            if (!it->is_golden && strcmp(it->item_type, "EQUIP") == 0) cands[cc++] = i;
        }
    }
    if (cc == 0) return 0;
    int32_t cnt = 0;
    for (int32_t i = 0; i < n && cnt < SH_SP_MAX_DRAFT_CARDS; i++) {
        int32_t pick = cands[sh_rng_int(&rt->rng_draft, cc)];
        mr_fill_item_card(&cat->items[pick], fam, &out[cnt++]);
    }
    return cnt;
}

static bool mr_tactic_bond_ok(const ShMatchRulesRuntime *rt, const ShSpTacticDef *t) {
    if (!t || t->buff_count == 0) return true;
    bool only_bond = true;
    bool any_live = false;
    for (int32_t i = 0; i < t->buff_count; i++) {
        const ShRuleBuff *bf = &t->buffs[i];
        if (strcmp(bf->key, "single_special_choice_gain_bond_chess") == 0) {
            const char *bid = mr_bb_str(bf->bb_str, bf->bb_str_count, "bond", "");
            if (mr_bond_live(rt, bid)) any_live = true;
        } else if (strcmp(bf->key, "global_special_choice_bond_addlayer") == 0) {
            char list[8][64];
            int32_t ln = mr_split_csv(mr_bb_str(bf->bb_str, bf->bb_str_count, "bond_list", ""), list, 8);
            for (int32_t k = 0; k < ln; k++) {
                if (mr_bond_live(rt, list[k])) any_live = true;
            }
        } else {
            only_bond = false;
        }
    }
    return !only_bond || any_live;
}

static int32_t mr_build_tactic_cards(ShMatchRulesRuntime *rt, int32_t n, int32_t round, ShSpDraftCard *out) {
    const ShSpDraftCatalog *sp = &rt->catalog->sp;
    bool official = sp->tactic_draft.valid;
    if (official && sp->tactic_draft.round_count > 0) {
        bool rm = false;
        for (int32_t i = 0; i < sp->tactic_draft.round_count; i++) {
            if (sp->tactic_draft.rounds[i] == round) rm = true;
        }
        official = rm;
    }
    int32_t cands[SH_SP_MAX_TACTIC_CARDS];
    double ws[SH_SP_MAX_TACTIC_CARDS];
    int32_t cc = 0;
    for (int32_t pass = 0; pass < 2 && cc == 0; pass++) {
        bool filter_ally = (pass == 0 && official && sp->tactic_draft.ally_only);
        for (int32_t i = 0; i < sp->tactic_count; i++) {
            const ShSpTacticDef *t = &sp->tactics[i];
            if (t->tactic_kind == SH_SP_TACTIC_TERRAIN && strcmp(t->stage_id, rt->stage_id) != 0) continue;
            if (filter_ally && t->tactic_kind != SH_SP_TACTIC_ALLY) continue;
            if (!mr_tactic_bond_ok(rt, t)) continue;
            double w = 1.0;
            if (official) {
                for (int32_t j = 0; j < sp->tactic_draft.weight_count; j++) {
                    if (strcmp(sp->tactic_draft.weight_ids[j], t->effect_id) == 0) {
                        w = sp->tactic_draft.weight_vals[j];
                        break;
                    }
                }
            }
            cands[cc] = i; ws[cc] = w; cc++;
        }
    }
    if (cc == 0) return 0;
    int32_t cnt = 0;
    for (int32_t i = 0; i < n && cnt < SH_SP_MAX_DRAFT_CARDS; i++) {
        int32_t p = mr_weighted_pick(&rt->rng_draft, ws, cc);
        if (p < 0) break;
        mr_fill_tactic_card(&sp->tactics[cands[p]], &out[cnt++]);
    }
    return cnt;
}

static void mr_sp_advance_turn(ShMatchRulesRuntime *rt) {
    ShSpDraftState *s = &rt->sp;
    if (!s->active || s->done) return;
    if (s->concurrent) {
        bool any = false;
        for (int32_t i = 0; i < s->order_count; i++) {
            if (sh_sp_draft_pending(rt, s->order[i])) { any = true; break; }
        }
        if (!any) s->done = true;
        return;
    }
    while (s->idx < s->order_count) {
        int32_t seat = s->order[s->idx];
        if (sh_sp_draft_pending(rt, seat)) break;
        s->idx++;
    }
    if (s->idx >= s->order_count) {
        s->done = true;
    }
}

SH_API bool sh_sp_draft_enter(ShMatchRulesRuntime *rt, int32_t round,
                              bool untimed, bool concurrent, bool humans_first) {
    if (!rt || !rt->catalog || !rt->match) return false;
    int32_t alive[SH_MAX_PLAYER_CAPACITY];
    int32_t alive_cnt = 0;
    for (int32_t i = 0; i < rt->match->num_players; i++) {
        if (!rt->match->players[i].eliminated) alive[alive_cnt++] = i;
    }
    if (alive_cnt == 0) return false;

    /* Find schedule for mode_id + round */
    const ShSpScheduleRound *sr = NULL;
    for (int32_t i = 0; i < rt->catalog->sp.schedule_count; i++) {
        const ShSpModeSchedule *ms = &rt->catalog->sp.schedules[i];
        if (strcmp(ms->mode_id, rt->mode_id) == 0) {
            for (int32_t j = 0; j < ms->round_count; j++) {
                if (ms->rounds[j].round == round) { sr = &ms->rounds[j]; break; }
            }
            break;
        }
    }
    ShSpScheduleRound fallback;
    if (!sr) {
        memset(&fallback, 0, sizeof(fallback));
        fallback.round = round;
        fallback.family_weight[SH_SP_FAMILY_SUPPLY] = 1.0;
        fallback.cards = rt->is_solo ? 3 : 6;
        fallback.supply_lo = 1;
        fallback.supply_hi = 1 + round / 3;
        if (fallback.supply_hi > 6) fallback.supply_hi = 6;
        fallback.bounty_draft = -1;
        sr = &fallback;
    }

    int32_t fam_i = mr_weighted_pick(&rt->rng_draft, sr->family_weight, SH_SP_MAX_FAMILIES);
    ShSpFamily fam = fam_i >= 0 ? (ShSpFamily)fam_i : SH_SP_FAMILY_SUPPLY;
    int32_t n = sr->cards > 0 ? (sr->cards > SH_SP_MAX_DRAFT_CARDS ? SH_SP_MAX_DRAFT_CARDS : sr->cards) : (rt->is_solo ? 3 : 6);

    ShSpDraftState *s = &rt->sp;
    memset(s, 0, sizeof(*s));
    for (int32_t i = 0; i < SH_MAX_PLAYER_CAPACITY; i++) s->picks[i] = -1;
    for (int32_t i = 0; i < SH_SP_MAX_DRAFT_CARDS; i++) s->taken[i] = -1;

    int32_t built = 0;
    if (fam == SH_SP_FAMILY_BOUNTY) {
        built = mr_build_bounty_cards(rt, n, sr->bounty_draft, round, s->cards);
    } else if (fam == SH_SP_FAMILY_TACTIC) {
        built = mr_build_tactic_cards(rt, n, round, s->cards);
    } else {
        built = mr_build_shop_or_supply_cards(rt, fam, n, sr->supply_lo, sr->supply_hi, round, s->cards);
    }
    if (built == 0 && fam != SH_SP_FAMILY_SUPPLY) {
        fam = SH_SP_FAMILY_SUPPLY;
        built = mr_build_shop_or_supply_cards(rt, fam, n, 1, 6, round, s->cards);
    }
    if (built == 0) return false;

    for (int32_t i = 0; i < built; i++) {
        s->cards[i].idx = i;
        s->cards[i].family = fam;
        s->cards[i].picked_by = -1;
    }

    s->active = true;
    s->done = false;
    s->round = round;
    s->family = fam;
    mr_copy_cstr(s->family_key, sizeof(s->family_key), rt->catalog->sp.families[fam].key);
    mr_copy_cstr(s->name, sizeof(s->name), rt->catalog->sp.families[fam].name);
    mr_copy_cstr(s->desc, sizeof(s->desc), rt->catalog->sp.families[fam].desc);
    mr_copy_cstr(s->event_id, sizeof(s->event_id), sr->event_ids[fam]);
    s->card_count = built;
    s->untimed = untimed;
    s->concurrent = concurrent;
    s->allow_repeat = rt->capacity_experiment;

    /* Order: shuffle for co-op, then humansFirst if requested */
    if (!rt->is_solo && alive_cnt > 1) sh_rng_shuffle_i32(&rt->rng_draft, alive, alive_cnt);
    if (humans_first) {
        int32_t out_o[SH_MAX_PLAYER_CAPACITY];
        int32_t oc = 0;
        for (int32_t i = 0; i < alive_cnt; i++) {
            if (!rt->match->players[alive[i]].is_bot) out_o[oc++] = alive[i];
        }
        for (int32_t i = 0; i < alive_cnt; i++) {
            if (rt->match->players[alive[i]].is_bot) out_o[oc++] = alive[i];
        }
        memcpy(s->order, out_o, (size_t)oc * sizeof(int32_t));
        s->order_count = oc;
    } else {
        memcpy(s->order, alive, (size_t)alive_cnt * sizeof(int32_t));
        s->order_count = alive_cnt;
    }
    s->idx = 0;
    mr_sp_advance_turn(rt);
    return true;
}

SH_API int32_t sh_sp_draft_turn(const ShSpDraftState *sp) {
    if (!sp || !sp->active || sp->done || sp->concurrent) return -1;
    if (sp->idx < 0 || sp->idx >= sp->order_count) return -1;
    return sp->order[sp->idx];
}

SH_API bool sh_sp_draft_card_available(const ShMatchRulesRuntime *rt, int32_t card_idx, int32_t seat) {
    if (!rt || !rt->sp.active || card_idx < 0 || card_idx >= rt->sp.card_count) return false;
    if (!rt->sp.allow_repeat && rt->sp.taken[card_idx] >= 0) return false;
    const ShSpDraftCard *c = &rt->sp.cards[card_idx];
    if (c->kind == SH_SP_CARD_ITEM && !mr_sp_item_available(rt, c->id, seat)) return false;
    return true;
}

SH_API bool sh_sp_draft_pending(const ShMatchRulesRuntime *rt, int32_t seat) {
    if (!mr_valid_seat(rt, seat) || !rt->sp.active || rt->sp.done) return false;
    if (rt->match->players[seat].eliminated) return false;
    if (rt->sp.picks[seat] >= 0) return false;
    for (int32_t i = 0; i < rt->sp.card_count; i++) {
        if (sh_sp_draft_card_available(rt, i, seat)) return true;
    }
    return false;
}

SH_API double sh_sp_draft_ai_score_card(const ShMatchRulesRuntime *rt, int32_t seat, const ShSpDraftCard *card) {
    if (!mr_valid_seat(rt, seat) || !card) return -1e9;
    const ShMatchPlayer *pl = &rt->match->players[seat];
    if (card->kind == SH_SP_CARD_ITEM) {
        double sc = (double)card->tier * 3.0;
        int32_t ii = sh_rules_find_item(rt->catalog, card->id);
        if (ii >= 0) {
            if (rt->catalog->items[ii].can_give_bond) sc += 8.0;
            if (rt->catalog->items[ii].give_bond_id[0]) sc += 2.0;
        }
        return sc;
    }
    if (card->kind == SH_SP_CARD_BOUNTY) {
        /* Expected payout minus risk penalty scaled by tier vs player level */
        double pay = (double)card->coin * (double)(card->rounds > 0 ? card->rounds : 1);
        double risk = (double)card->tier * (card->tier > pl->level ? 2.5 : 1.0);
        return pay * 1.5 - risk + (card->payout == SH_SP_PAYOUT_KILL ? 1.0 : 0.0);
    }
    if (card->kind == SH_SP_CARD_TACTIC) {
        double sc = card->team ? 6.0 : 4.0;
        int32_t ti = sh_rules_find_tactic(rt->catalog, card->id);
        if (ti >= 0) {
            const ShSpTacticDef *td = &rt->catalog->sp.tactics[ti];
            for (int32_t i = 0; i < td->buff_count; i++) {
                const ShRuleBuff *bf = &td->buffs[i];
                if (strcmp(bf->key, "global_special_choice_gain_coin") == 0)
                    sc += mr_bb_num(bf->bb, bf->bb_count, "count", 1.0) * 3.0;
                else if (strcmp(bf->key, "global_special_choice_refresh_free") == 0)
                    sc += mr_bb_num(bf->bb, bf->bb_count, "count", 1.0) * 2.5;
                else if (strcmp(bf->key, "global_special_choice_bond_addlayer") == 0)
                    sc += mr_bb_num(bf->bb, bf->bb_count, "count", 8.0) * 0.6;
                else if (strcmp(bf->key, "single_special_choice_gloden_char_chess") == 0)
                    sc += 9.0;
                else if (strcmp(bf->key, "single_special_choice_gloden_equip_chess") == 0)
                    sc += 7.0;
                else if (strcmp(bf->key, "global_special_choice_gain_equip") == 0)
                    sc += mr_bb_num(bf->bb, bf->bb_count, "count", 1.0) * 3.5;
                else if (strcmp(bf->key, "single_special_choice_gain_bond_chess") == 0)
                    sc += 5.0;
            }
        }
        return sc;
    }
    return 0.0;
}

SH_API int32_t sh_sp_draft_ai_pick(const ShMatchRulesRuntime *rt, int32_t seat) {
    if (!mr_valid_seat(rt, seat) || !rt->sp.active) return -1;
    int32_t best = -1;
    double best_score = -1e18;
    for (int32_t i = 0; i < rt->sp.card_count; i++) {
        if (!sh_sp_draft_card_available(rt, i, seat)) continue;
        double sc = sh_sp_draft_ai_score_card(rt, seat, &rt->sp.cards[i]);
        if (sc > best_score) {
            best_score = sc;
            best = i;
        }
    }
    return best;
}

static void mr_add_bounty_card(ShMatchRulesRuntime *rt, int32_t seat, const ShSpDraftCard *card) {
    if (!mr_valid_seat(rt, seat) || !card) return;
    ShRulesSeatState *st = &rt->seats[seat];
    if (st->bounty_count >= SH_RULES_MAX_BOUNTIES) return;
    ShActiveBounty *ab = &st->bounties[st->bounty_count++];
    ab->id = ++rt->next_effect_uid;
    ab->card = *card;
    ab->rounds_left = card->rounds > 0 ? card->rounds : 1;
}

static void mr_apply_card_single(ShMatchRulesRuntime *rt, int32_t seat, const ShSpDraftCard *card) {
    if (!mr_valid_seat(rt, seat) || !card) return;
    ShMatchPlayer *pl = &rt->match->players[seat];
    ShRulesSeatState *st = &rt->seats[seat];

    if (card->kind == SH_SP_CARD_BOUNTY) {
        mr_add_bounty_card(rt, seat, card);
        return;
    }
    if (card->kind == SH_SP_CARD_ITEM) {
        mr_grant_item(rt, seat, card->id);
        return;
    }
    if (card->kind != SH_SP_CARD_TACTIC) return;

    int32_t ti = sh_rules_find_tactic(rt->catalog, card->id);
    if (ti < 0) {
        mr_add_effect(rt, seat, card->id, card->name, true, false);
        return;
    }
    const ShSpTacticDef *td = &rt->catalog->sp.tactics[ti];
    bool handled = false;
    bool needs_battle_ref = false;
    ShRuleEffectRef battle_mod;
    memset(&battle_mod, 0, sizeof(battle_mod));
    battle_mod.ally_respawn_mul = 1.0;
    battle_mod.enemy_atk_mul = 1.0;
    battle_mod.enemy_hp_mul = 1.0;

    for (int32_t i = 0; i < td->buff_count; i++) {
        const ShRuleBuff *bf = &td->buffs[i];
        int32_t cnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1.0);
        if (cnt < 1) cnt = 1;
        if (cnt > 10) cnt = 10;

        if (strcmp(bf->key, "global_special_choice_gain_equip") == 0) {
            const char *pool_id = mr_bb_str(bf->bb_str, bf->bb_str_count, "pool", "");
            for (int32_t k = 0; k < cnt; k++) {
                const char *iid = mr_roll_pool_item(rt, pool_id, pl->level, false, NULL, 0);
                if (iid) mr_grant_item(rt, seat, iid);
            }
            handled = true;
        } else if (strcmp(bf->key, "global_special_choice_bond_addlayer") == 0) {
            char blist[8][64];
            int32_t bn = mr_split_csv(mr_bb_str(bf->bb_str, bf->bb_str_count, "bond_list", ""), blist, 8);
            for (int32_t k = 0; k < bn; k++) {
                sh_rules_add_layers(rt, seat, blist[k], cnt, false);
            }
            handled = true;
        } else if (strcmp(bf->key, "global_special_choice_gain_coin") == 0) {
            pl->gold += cnt;
            handled = true;
        } else if (strcmp(bf->key, "global_special_choice_refresh_free") == 0) {
            pl->free_refreshes += cnt;
            handled = true;
        } else if (strcmp(bf->key, "single_special_choice_gloden_equip_chess") == 0) {
            ShRuleEffectRef *er = mr_add_effect(rt, seat, "effect:builtin_next_buy_golden_item", card->name, false, false);
            if (er) er->counter = cnt;
            handled = true;
        } else if (strcmp(bf->key, "single_special_choice_gloden_char_chess") == 0) {
            ShRuleEffectRef *er = mr_add_effect(rt, seat, "effect:builtin_next_buy_elite", card->name, false, false);
            if (er) er->counter = cnt;
            handled = true;
        } else if (strcmp(bf->key, "single_special_choice_gain_bond_chess") == 0) {
            const char *bond = mr_bb_str(bf->bb_str, bf->bb_str_count, "bond", "");
            for (int32_t k = 0; k < cnt; k++) {
                int32_t cid = mr_roll_chess_filtered(rt, pl->level > 0 ? pl->level : 1, 0, bond, -1);
                if (cid < 0) cid = mr_roll_chess_filtered(rt, 6, 0, bond, -1);
                if (cid >= 0) mr_grant_chess(rt, seat, cid, false);
            }
            handled = true;
        } else if (strcmp(bf->key, "auto_chess_change_map") == 0) {
            for (int32_t j = 0; j < bf->bb_count; j++) {
                if (strchr(bf->bb[j].key, '#') && st->device_count < SH_RULES_MAX_DEVICE_OVERRIDES) {
                    int32_t di = -1;
                    for (int32_t d = 0; d < st->device_count; d++) {
                        if (strcmp(st->devices[d].alias, bf->bb[j].key) == 0) { di = d; break; }
                    }
                    if (di < 0) {
                        di = st->device_count++;
                        mr_copy_cstr(st->devices[di].alias, sizeof(st->devices[di].alias), bf->bb[j].key);
                    }
                    st->devices[di].active = (bf->bb[j].val != 0.0);
                }
            }
            needs_battle_ref = true;
        } else if (strcmp(bf->key, "global_special_choice_all_activated") == 0) {
            /* marker only */
        } else {
            needs_battle_ref = true;
            if (strcmp(bf->key, "enemy_attribute_mul") == 0) {
                battle_mod.enemy_atk_mul *= mr_bb_num(bf->bb, bf->bb_count, "atk", 1.0);
                battle_mod.enemy_hp_mul *= mr_bb_num(bf->bb, bf->bb_count, "max_hp", 1.0);
            } else if (strcmp(bf->key, "enemy_attribute_add") == 0) {
                battle_mod.enemy_def_add += mr_bb_num(bf->bb, bf->bb_count, "def", 0.0);
                battle_mod.enemy_res_add += mr_bb_num(bf->bb, bf->bb_count, "magic_resistance", 0.0);
            } else if (strcmp(bf->key, "char_respawntime_mul") == 0) {
                battle_mod.ally_respawn_mul *= mr_bb_num(bf->bb, bf->bb_count, "respawn_time", 1.0);
            } else if (strcmp(bf->key, "env_gbuff_new_with_verify") == 0 || strcmp(bf->key, "env_gbuff_new") == 0) {
                battle_mod.ally_atk_pct += mr_bb_num(bf->bb, bf->bb_count, "atk", 0.0);
                battle_mod.ally_def_pct += mr_bb_num(bf->bb, bf->bb_count, "def", 0.0);
                battle_mod.ally_hp_pct += mr_bb_num(bf->bb, bf->bb_count, "max_hp", 0.0);
                battle_mod.ally_heal_on_dmg += mr_bb_num(bf->bb, bf->bb_count, "value", 0.0);
            }
        }
    }

    if (needs_battle_ref || !handled) {
        char ekey[80];
        snprintf(ekey, sizeof(ekey), "choice:%s", card->id);
        ShRuleEffectRef *er = mr_add_effect(rt, seat, ekey, card->name, true, false);
        if (er) {
            er->ally_atk_pct = battle_mod.ally_atk_pct;
            er->ally_def_pct = battle_mod.ally_def_pct;
            er->ally_hp_pct = battle_mod.ally_hp_pct;
            er->ally_respawn_mul = battle_mod.ally_respawn_mul;
            er->ally_heal_on_dmg = battle_mod.ally_heal_on_dmg;
            er->enemy_atk_mul = battle_mod.enemy_atk_mul;
            er->enemy_def_add = battle_mod.enemy_def_add;
            er->enemy_res_add = battle_mod.enemy_res_add;
            er->enemy_hp_mul = battle_mod.enemy_hp_mul;
        }
    }
}

SH_API bool sh_sp_draft_apply_card(ShMatchRulesRuntime *rt, int32_t seat, const ShSpDraftCard *card) {
    if (!mr_valid_seat(rt, seat) || !card) return false;
    if (card->kind == SH_SP_CARD_TACTIC && card->team) {
        for (int32_t s = 0; s < rt->match->num_players; s++) {
            if (!rt->match->players[s].eliminated) {
                mr_apply_card_single(rt, s, card);
                sh_bonds_recompute_ext(rt, s);
            }
        }
    } else {
        mr_apply_card_single(rt, seat, card);
        sh_bonds_recompute_ext(rt, seat);
    }
    rt->sp_cards_applied++;
    return true;
}

SH_API ShMatchErr sh_sp_draft_pick(ShMatchRulesRuntime *rt, int32_t seat, int32_t card_idx) {
    if (!rt || !rt->sp.active || rt->sp.done) return SH_MATCH_ERR_INVALID_ARG;
    if (!mr_valid_seat(rt, seat)) return SH_MATCH_ERR_INVALID_SEAT;
    if (rt->match->players[seat].eliminated) return SH_MATCH_ERR_ELIMINATED;
    if (rt->sp.picks[seat] >= 0) return SH_MATCH_ERR_BAD_TARGET;
    if (!rt->sp.concurrent && sh_sp_draft_turn(&rt->sp) != seat) return SH_MATCH_ERR_BAD_TARGET;
    if (card_idx < 0 || card_idx >= rt->sp.card_count) return SH_MATCH_ERR_BAD_SLOT;
    if (!sh_sp_draft_card_available(rt, card_idx, seat)) return SH_MATCH_ERR_SOLD_OUT;

    rt->sp.picks[seat] = card_idx;
    if (rt->sp.taken[card_idx] < 0) rt->sp.taken[card_idx] = seat;
    if (rt->sp.cards[card_idx].picked_by < 0) rt->sp.cards[card_idx].picked_by = seat;
    sh_sp_draft_apply_card(rt, seat, &rt->sp.cards[card_idx]);
    mr_sp_advance_turn(rt);
    return SH_MATCH_OK;
}

SH_API ShMatchErr sh_sp_offer_bounty_choice(ShMatchRulesRuntime *rt, int32_t seat, const char *source_item_id) {
    if (!mr_valid_seat(rt, seat)) return SH_MATCH_ERR_INVALID_SEAT;
    if (rt->match->players[seat].eliminated) return SH_MATCH_ERR_ELIMINATED;
    ShRulesSeatState *st = &rt->seats[seat];
    if (st->personal_choice.active) return SH_MATCH_ERR_BAD_TARGET;

    int32_t cands[SH_SP_MAX_BOUNTY_CARDS];
    int32_t cc = 0;
    for (int32_t i = 0; i < rt->catalog->sp.bounty_count; i++) {
        const ShSpBountyDef *b = &rt->catalog->sp.bounties[i];
        if (b->payout == SH_SP_PAYOUT_PERFECT && mr_has_enemy(rt->catalog, b->enemy_key)) {
            cands[cc++] = i;
        }
    }
    if (cc == 0) return SH_MATCH_ERR_BAD_TARGET;
    sh_rng_shuffle_i32(&rt->rng_meta, cands, cc);
    int32_t take = cc < SH_SP_PERSONAL_OFFER_SIZE ? cc : SH_SP_PERSONAL_OFFER_SIZE;
    memset(&st->personal_choice, 0, sizeof(st->personal_choice));
    st->personal_choice.active = true;
    snprintf(st->personal_choice.id, sizeof(st->personal_choice.id), "choice.%u", ++rt->next_effect_uid);
    st->personal_choice.round = rt->match->round;
    mr_copy_cstr(st->personal_choice.source_item_id, sizeof(st->personal_choice.source_item_id),
                 source_item_id ? source_item_id : "chess_item_6_03_m");
    st->personal_choice.card_count = take;
    for (int32_t i = 0; i < take; i++) {
        mr_fill_bounty_card(&rt->catalog->sp.bounties[cands[i]], &st->personal_choice.cards[i]);
        st->personal_choice.cards[i].idx = i;
    }
    return SH_MATCH_OK;
}

SH_API ShMatchErr sh_sp_pick_personal_choice(ShMatchRulesRuntime *rt, int32_t seat,
                                             int32_t idx, const char *choice_id) {
    if (!mr_valid_seat(rt, seat)) return SH_MATCH_ERR_INVALID_SEAT;
    ShRulesSeatState *st = &rt->seats[seat];
    if (!st->personal_choice.active) return SH_MATCH_ERR_BAD_TARGET;
    if (choice_id && strcmp(st->personal_choice.id, choice_id) != 0) return SH_MATCH_ERR_BAD_TARGET;
    if (idx < 0 || idx >= st->personal_choice.card_count) return SH_MATCH_ERR_BAD_SLOT;
    mr_add_bounty_card(rt, seat, &st->personal_choice.cards[idx]);
    st->personal_choice.active = false;
    return SH_MATCH_OK;
}

/* JSON string buffer builder with safe overflow counting */
typedef struct MrJBuf {
    char  *buf;
    size_t cap;
    size_t len;
} MrJBuf;

static void mrjb_puts(MrJBuf *b, const char *s) {
    if (!s) return;
    while (*s) {
        if (b->buf && b->len + 1 < b->cap) b->buf[b->len] = *s;
        b->len++;
        s++;
    }
}

static void mrjb_putc(MrJBuf *b, char c) {
    if (b->buf && b->len + 1 < b->cap) b->buf[b->len] = c;
    b->len++;
}

static void mrjb_int(MrJBuf *b, int32_t v) {
    char tmp[32];
    snprintf(tmp, sizeof(tmp), "%d", v);
    mrjb_puts(b, tmp);
}

static void mrjb_jstr(MrJBuf *b, const char *s) {
    mrjb_putc(b, '"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            unsigned char c = *p;
            if (c == '"') mrjb_puts(b, "\\\"");
            else if (c == '\\') mrjb_puts(b, "\\\\");
            else if (c == '\n') mrjb_puts(b, "\\n");
            else if (c == '\r') mrjb_puts(b, "\\r");
            else if (c == '\t') mrjb_puts(b, "\\t");
            else if (c < 0x20u) {
                char esc[8];
                snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)c);
                mrjb_puts(b, esc);
            } else {
                mrjb_putc(b, (char)c);
            }
        }
    }
    mrjb_putc(b, '"');
}

static void mr_pid_str(const char *const *pids, int32_t seat, char *tmp, size_t cap) {
    if (pids && seat >= 0 && pids[seat] && pids[seat][0]) {
        mr_copy_cstr(tmp, cap, pids[seat]);
    } else {
        snprintf(tmp, cap, "p%d", seat + 1);
    }
}

SH_API size_t sh_match_rules_emit_sp_draft_json(
    const ShMatchRulesRuntime *rt,
    const char *const *player_id_strs,
    char *buf,
    size_t cap) {
    MrJBuf jb = { .buf = buf, .cap = cap, .len = 0 };
    if (!rt || !rt->sp.active) {
        mrjb_puts(&jb, "null");
        if (buf && cap > 0) buf[jb.len < cap ? jb.len : cap - 1] = '\0';
        return jb.len;
    }
    const ShSpDraftState *s = &rt->sp;
    int32_t turn_seat = sh_sp_draft_turn(s);
    char pid_tmp[64];

    mrjb_puts(&jb, "{\"family\":"); mrjb_jstr(&jb, s->family_key);
    mrjb_puts(&jb, ",\"name\":"); mrjb_jstr(&jb, s->name);
    mrjb_puts(&jb, ",\"desc\":"); mrjb_jstr(&jb, s->desc);
    mrjb_puts(&jb, ",\"eventId\":");
    if (s->event_id[0]) mrjb_jstr(&jb, s->event_id);
    else mrjb_puts(&jb, "null");

    /* cards[] */
    mrjb_puts(&jb, ",\"cards\":[");
    for (int32_t i = 0; i < s->card_count; i++) {
        if (i > 0) mrjb_putc(&jb, ',');
        const ShSpDraftCard *c = &s->cards[i];
        const char *kstr = c->kind == SH_SP_CARD_BOUNTY ? "bounty" :
                           c->kind == SH_SP_CARD_ITEM ? "item" : "tactic";
        bool sold_out = (c->kind == SH_SP_CARD_ITEM) && !mr_sp_item_available(rt, c->id, turn_seat);
        mrjb_puts(&jb, "{\"idx\":"); mrjb_int(&jb, c->idx);
        mrjb_puts(&jb, ",\"kind\":"); mrjb_jstr(&jb, kstr);
        mrjb_puts(&jb, ",\"id\":"); mrjb_jstr(&jb, c->id);
        mrjb_puts(&jb, ",\"name\":"); mrjb_jstr(&jb, c->name);
        mrjb_puts(&jb, ",\"desc\":"); mrjb_jstr(&jb, c->desc);
        mrjb_puts(&jb, ",\"tier\":");
        if (c->tier > 0) mrjb_int(&jb, c->tier);
        else mrjb_puts(&jb, "null");
        if (c->kind == SH_SP_CARD_BOUNTY) {
            mrjb_puts(&jb, ",\"descRaw\":"); mrjb_jstr(&jb, c->desc_raw);
            mrjb_puts(&jb, ",\"coin\":"); mrjb_int(&jb, c->coin);
            mrjb_puts(&jb, ",\"payout\":"); mrjb_jstr(&jb, c->payout == SH_SP_PAYOUT_PERFECT ? "perfect" : "kill");
            mrjb_puts(&jb, ",\"rounds\":"); mrjb_int(&jb, c->rounds);
            mrjb_puts(&jb, ",\"enemyKey\":"); mrjb_jstr(&jb, c->enemy_key);
            mrjb_puts(&jb, ",\"count\":"); mrjb_int(&jb, c->count);
        } else if (c->kind == SH_SP_CARD_ITEM) {
            mrjb_puts(&jb, ",\"price\":0");
        } else if (c->kind == SH_SP_CARD_TACTIC) {
            mrjb_puts(&jb, ",\"team\":"); mrjb_puts(&jb, c->team ? "true" : "false");
            const char *tk = c->tactic_kind == SH_SP_TACTIC_ENEMY_DEBUF ? "enemyDebuff" :
                             c->tactic_kind == SH_SP_TACTIC_TERRAIN ? "terrain" : "ally";
            mrjb_puts(&jb, ",\"tacticKind\":"); mrjb_jstr(&jb, tk);
        }
        mrjb_puts(&jb, ",\"soldOut\":"); mrjb_puts(&jb, sold_out ? "true" : "false");
        mrjb_puts(&jb, ",\"pickedBy\":");
        if (c->picked_by >= 0) {
            mr_pid_str(player_id_strs, c->picked_by, pid_tmp, sizeof(pid_tmp));
            mrjb_jstr(&jb, pid_tmp);
        } else {
            mrjb_puts(&jb, "null");
        }
        mrjb_putc(&jb, '}');
    }
    mrjb_putc(&jb, ']');

    /* order[] */
    mrjb_puts(&jb, ",\"order\":[");
    for (int32_t i = 0; i < s->order_count; i++) {
        if (i > 0) mrjb_putc(&jb, ',');
        mr_pid_str(player_id_strs, s->order[i], pid_tmp, sizeof(pid_tmp));
        mrjb_jstr(&jb, pid_tmp);
    }
    mrjb_putc(&jb, ']');

    /* turn */
    mrjb_puts(&jb, ",\"turn\":");
    if (turn_seat >= 0) {
        mr_pid_str(player_id_strs, turn_seat, pid_tmp, sizeof(pid_tmp));
        mrjb_jstr(&jb, pid_tmp);
    } else {
        mrjb_puts(&jb, "null");
    }

    /* picks{} */
    mrjb_puts(&jb, ",\"picks\":{");
    bool first = true;
    for (int32_t seat = 0; seat < rt->match->num_players; seat++) {
        if (s->picks[seat] >= 0) {
            if (!first) mrjb_putc(&jb, ',');
            first = false;
            mr_pid_str(player_id_strs, seat, pid_tmp, sizeof(pid_tmp));
            mrjb_jstr(&jb, pid_tmp);
            mrjb_putc(&jb, ':');
            mrjb_int(&jb, s->picks[seat]);
        }
    }
    mrjb_putc(&jb, '}');

    /* taken{} */
    mrjb_puts(&jb, ",\"taken\":{");
    first = true;
    for (int32_t i = 0; i < s->card_count; i++) {
        if (s->taken[i] >= 0) {
            if (!first) mrjb_putc(&jb, ',');
            first = false;
            char idx_str[16];
            snprintf(idx_str, sizeof(idx_str), "%d", i);
            mrjb_jstr(&jb, idx_str);
            mrjb_putc(&jb, ':');
            mr_pid_str(player_id_strs, s->taken[i], pid_tmp, sizeof(pid_tmp));
            mrjb_jstr(&jb, pid_tmp);
        }
    }
    mrjb_putc(&jb, '}');

    mrjb_puts(&jb, ",\"untimed\":"); mrjb_puts(&jb, s->untimed ? "true" : "false");
    if (s->allow_repeat) mrjb_puts(&jb, ",\"allowRepeat\":true");
    if (s->concurrent) mrjb_puts(&jb, ",\"concurrent\":true");
    mrjb_putc(&jb, '}');

    if (buf && cap > 0) buf[jb.len < cap ? jb.len : cap - 1] = '\0';
    return jb.len;
}

/* =========================================================================
 * Section 2: Bands (All 40 Strategies) & Active Band Command Runtime
 * ========================================================================= */

static const ShBandSkillDef *mr_find_skill_row(const ShMatchRulesCatalog *cat, const char *effect_id) {
    if (!cat || !effect_id || !*effect_id) return NULL;
    for (int32_t i = 0; i < cat->band_count; i++) {
        for (int32_t j = 0; j < cat->bands[i].skill_count; j++) {
            if (strcmp(cat->bands[i].skills[j].effect_id, effect_id) == 0) {
                return &cat->bands[i].skills[j];
            }
        }
    }
    return NULL;
}

static ShBandCommandRecord *mr_cmd_record(ShBandCommandState *cmd, const ShBandSkillDef *sk, int32_t round) {
    for (int32_t i = 0; i < cmd->record_count; i++) {
        if (strcmp(cmd->records[i].effect_id, sk->effect_id) == 0) {
            if (cmd->records[i].round != round) {
                cmd->records[i].round = round;
                cmd->records[i].used = 0;
            }
            return &cmd->records[i];
        }
    }
    if (cmd->record_count >= SH_BAND_MAX_SKILLS * 2) return NULL;
    ShBandCommandRecord *r = &cmd->records[cmd->record_count++];
    memset(r, 0, sizeof(*r));
    mr_copy_cstr(r->effect_id, sizeof(r->effect_id), sk->effect_id);
    r->current_cost = sk->cost;
    r->round = round;
    return r;
}

static bool mr_skill_unlocked(const ShMatchRulesRuntime *rt, int32_t seat, const ShBandSkillDef *s) {
    if (!s || !s->unlock_type[0]) return false;
    if (strcmp(s->unlock_type, "band_skill_load_by_round") == 0)
        return rt->match->round >= atoi(s->unlock_param_a);
    if (strcmp(s->unlock_type, "band_skill_load_by_shop_lv") == 0)
        return rt->match->players[seat].level >= atoi(s->unlock_param_a);
    if (strcmp(s->unlock_type, "band_skill_load_by_coin_cost") == 0)
        return rt->seats[seat].total_gold_spent >= atoi(s->unlock_param_a);
    if (strcmp(s->unlock_type, "band_skill_load_by_bond_act_count") == 0) {
        int32_t bi = sh_rules_find_bond(rt->catalog, s->unlock_param_a);
        return bi >= 0 && rt->seats[seat].bond_counts[bi] >= s->unlock_param_b;
    }
    return false;
}

SH_API bool sh_band_keeps_funds(const ShMatchRulesRuntime *rt, int32_t seat) {
    if (!mr_valid_seat(rt, seat)) return false;
    const ShRulesSeatState *st = &rt->seats[seat];
    if (st->command.active) {
        const ShBandSkillDef *sk = mr_find_skill_row(rt->catalog, st->command.current_effect_id);
        if (sk) {
            for (int32_t i = 0; i < sk->buff_count; i++) {
                if (strcmp(sk->buffs[i].key, "coin_carry_over") == 0) return true;
            }
        }
        return false;
    }
    int32_t bi = sh_rules_find_band(rt->catalog, st->band_id);
    if (bi < 0) return false;
    for (int32_t i = 0; i < rt->catalog->bands[bi].buff_count; i++) {
        if (strcmp(rt->catalog->bands[bi].buffs[i].key, "coin_carry_over") == 0) return true;
    }
    return false;
}

SH_API void sh_band_sync_command(ShMatchRulesRuntime *rt, int32_t seat) {
    if (!mr_valid_seat(rt, seat)) return;
    ShRulesSeatState *st = &rt->seats[seat];
    int32_t bi = sh_rules_find_band(rt->catalog, st->band_id);
    if (bi < 0 || rt->catalog->bands[bi].skill_count == 0) {
        st->command.active = false;
        return;
    }
    const ShBandRuleDef *band = &rt->catalog->bands[bi];
    if (!st->command.active || strcmp(st->command.band_id, band->band_id) != 0) {
        memset(&st->command, 0, sizeof(st->command));
        st->command.active = true;
        mr_copy_cstr(st->command.band_id, sizeof(st->command.band_id), band->band_id);
        mr_copy_cstr(st->command.current_effect_id, sizeof(st->command.current_effect_id), band->skills[0].effect_id);
        mr_cmd_record(&st->command, &band->skills[0], rt->match->round);
    }
    for (int32_t step = 0; step < 32; step++) {
        const ShBandSkillDef *cur = mr_find_skill_row(rt->catalog, st->command.current_effect_id);
        if (!cur || !cur->next_effect_id[0] || !mr_skill_unlocked(rt, seat, cur)) break;
        const ShBandSkillDef *nxt = mr_find_skill_row(rt->catalog, cur->next_effect_id);
        if (!nxt) break;
        ShBandCommandRecord *old_rec = mr_cmd_record(&st->command, cur, rt->match->round);
        int32_t prev_used = (old_rec && old_rec->round == rt->match->round) ? old_rec->used : 0;
        mr_copy_cstr(st->command.current_effect_id, sizeof(st->command.current_effect_id), nxt->effect_id);
        ShBandCommandRecord *new_rec = mr_cmd_record(&st->command, nxt, rt->match->round);
        if (new_rec) new_rec->used = prev_used;
    }
}

SH_API void sh_band_begin_command_prep(ShMatchRulesRuntime *rt, int32_t seat) {
    if (!mr_valid_seat(rt, seat)) return;
    sh_band_sync_command(rt, seat);
    ShRulesSeatState *st = &rt->seats[seat];
    for (int32_t i = 0; i < st->command.record_count; i++) {
        if (st->command.records[i].round != rt->match->round) {
            st->command.records[i].round = rt->match->round;
            st->command.records[i].used = 0;
        }
    }
    int32_t keep = 0;
    for (int32_t i = 0; i < st->mark_count; i++) {
        if (st->marks[i].persistent || st->marks[i].round == rt->match->round) {
            st->marks[keep++] = st->marks[i];
        }
    }
    st->mark_count = keep;
}

SH_API int32_t sh_band_command_targets(const ShMatchRulesRuntime *rt, int32_t seat,
                                       ShBandCommandTarget *out_targets, int32_t max_targets) {
    if (!mr_valid_seat(rt, seat) || !out_targets || max_targets <= 0) return 0;
    const ShRulesSeatState *st = &rt->seats[seat];
    if (!st->command.active) return 0;
    const ShBandSkillDef *sk = mr_find_skill_row(rt->catalog, st->command.current_effect_id);
    if (!sk) return 0;
    const ShMatchPlayer *pl = &rt->match->players[seat];
    int32_t cnt = 0;
    if (sk->target_type == SH_BAND_TGT_NO_TARGET) {
        memset(&out_targets[0], 0, sizeof(out_targets[0]));
        out_targets[0].slot = -1;
        return 1;
    }
    if (sk->target_type == SH_BAND_TGT_COMMON_CHESS) {
        bool need_non_gold = false;
        for (int32_t i = 0; i < sk->buff_count; i++) {
            if (strcmp(sk->buffs[i].key, "skill_upgrade_char") == 0) need_non_gold = true;
            if (strcmp(sk->buffs[i].key, "skill_mark_char_inst_tag") == 0 &&
                strcmp(mr_bb_str(sk->buffs[i].bb_str, sk->buffs[i].bb_str_count, "cond", ""), "gold") == 0) {
                need_non_gold = true;
            }
        }
        for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS && cnt < max_targets; i++) {
            if (pl->board[i].active && pl->board[i].kind == SH_PIECE_CHESS) {
                if (need_non_gold && pl->board[i].star >= 2) continue;
                out_targets[cnt++] = (ShBandCommandTarget){ .uid = pl->board[i].uid, .slot = -1 };
            }
        }
        for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS && cnt < max_targets; i++) {
            if (pl->hand[i].active && pl->hand[i].kind == SH_PIECE_CHESS) {
                if (need_non_gold && pl->hand[i].star >= 2) continue;
                out_targets[cnt++] = (ShBandCommandTarget){ .uid = pl->hand[i].uid, .slot = -1 };
            }
        }
        return cnt;
    }
    if (sk->target_type == SH_BAND_TGT_SHOP_SLOT) {
        uint8_t want_kind = strcmp(sk->target_filter, "EQUIP") == 0 ? SH_SLOT_ITEM : SH_SLOT_CHESS;
        for (int32_t i = 0; i < SH_MATCH_SHOP_SLOTS && cnt < max_targets; i++) {
            if (pl->shop[i].kind == want_kind && !pl->shop[i].bought && pl->shop[i].chess_idx >= 0) {
                out_targets[cnt++] = (ShBandCommandTarget){ .uid = 0, .slot = i };
            }
        }
        return cnt;
    }
    if (sk->target_type == SH_BAND_TGT_MAP_TILE) {
        for (int32_t r = SH_BOARD_R0; r <= SH_BOARD_R1 && cnt < max_targets; r++) {
            for (int32_t c = SH_BOARD_C0; c <= SH_BOARD_C1 && cnt < max_targets; c++) {
                out_targets[cnt++] = (ShBandCommandTarget){ .uid = 0, .slot = -1, .row = r, .col = c };
            }
        }
        return cnt;
    }
    return 0;
}

SH_API ShMatchErr sh_band_use_command(ShMatchRulesRuntime *rt, int32_t seat,
                                      const char *effect_id, const ShBandCommandTarget *target) {
    if (!mr_valid_seat(rt, seat)) return SH_MATCH_ERR_INVALID_SEAT;
    ShMatchPlayer *pl = &rt->match->players[seat];
    if (pl->eliminated) return SH_MATCH_ERR_ELIMINATED;
    sh_band_sync_command(rt, seat);
    ShRulesSeatState *st = &rt->seats[seat];
    if (!st->command.active) return SH_MATCH_ERR_BAD_TARGET;
    const ShBandSkillDef *sk = mr_find_skill_row(rt->catalog, st->command.current_effect_id);
    if (!sk || (effect_id && strcmp(effect_id, sk->effect_id) != 0)) return SH_MATCH_ERR_BAD_TARGET;
    if (sk->type != SH_BAND_SKILL_ACTIVE) return SH_MATCH_ERR_BAD_TARGET;
    ShBandCommandRecord *rec = mr_cmd_record(&st->command, sk, rt->match->round);
    if (!rec) return SH_MATCH_ERR_BAD_TARGET;
    if (sk->avail_type == SH_BAND_AVAIL_COOLDOWN && rt->match->round < rec->ready_round) return SH_MATCH_ERR_BAD_TARGET;
    if (sk->avail_type == SH_BAND_AVAIL_ROUND_RESET && rec->used >= sk->avail_count) return SH_MATCH_ERR_BAD_TARGET;
    if (sk->avail_type == SH_BAND_AVAIL_ALL_LIMIT && rec->total_used >= sk->avail_count) return SH_MATCH_ERR_BAD_TARGET;
    if (sk->unusable_at_special_recruit && st->offer_count > 0) return SH_MATCH_ERR_BAD_TARGET;
    if (pl->gold < rec->current_cost) return SH_MATCH_ERR_NO_GOLD;

    int32_t cost = rec->current_cost;
    int32_t cd_override = -1;
    ShMatchUnit *piece = (target && target->uid) ? mr_find_unit_loc(pl, target->uid, NULL, NULL) : NULL;

    /* Validate target before payment */
    if (sk->target_type == SH_BAND_TGT_COMMON_CHESS && !piece) return SH_MATCH_ERR_BAD_TARGET;
    if (sk->target_type == SH_BAND_TGT_SHOP_SLOT &&
        (!target || target->slot < 0 || target->slot >= SH_MATCH_SHOP_SLOTS || pl->shop[target->slot].bought)) {
        return SH_MATCH_ERR_BAD_SLOT;
    }

    pl->gold -= cost;
    st->round_spent += cost;
    st->total_gold_spent += cost;
    rec->used++;
    rec->total_used++;

    for (int32_t i = 0; i < sk->buff_count; i++) {
        const ShRuleBuff *bf = &sk->buffs[i];
        if (strcmp(bf->key, "skill_gain_gold_cd_by_gold") == 0) {
            int32_t lo = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "mingold", 1);
            int32_t hi = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "maxgold", lo);
            int32_t g = lo + (hi > lo ? sh_rng_int(&rt->rng_meta, hi - lo + 1) : 0);
            pl->gold += g;
            cd_override = g;
        } else if (strcmp(bf->key, "skill_upgrade_char") == 0 && piece && piece->star < 2) {
            piece->star = 2;
        } else if (strcmp(bf->key, "skill_next_equip_buy_discount") == 0) {
            if (st->discount_count < SH_RULES_MAX_DISCOUNTS) {
                st->discounts[st->discount_count++] = (ShCommandDiscount){
                    .remaining = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "times", 1),
                    .amount = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1)
                };
            }
        } else if (strcmp(bf->key, "skill_copy_char_with_equip") == 0 && piece) {
            ShMatchUnit *cp = mr_grant_chess(rt, seat, piece->chess_idx, piece->star >= 2);
            if (cp) {
                for (int32_t k = 0; k < piece->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
                    cp->items[cp->item_count++] = piece->items[k];
                }
            }
        } else if (strcmp(bf->key, "skill_act_bond_grow_garr_cnt") == 0 && piece) {
            int32_t init_cnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "initial_count", 1);
            int32_t bs[8];
            int32_t bn = mr_piece_bonds(rt, seat, piece, bs, 8);
            for (int32_t k = 0; k < bn; k++) {
                if (st->bond_active_mask & (UINT32_C(1) << (unsigned)bs[k])) {
                    sh_rules_add_layers(rt, seat, rt->catalog->bonds[bs[k]].bond_id, init_cnt, true);
                }
            }
        } else if (strcmp(bf->key, "skill_drop_hp_to_low_gain_coin") == 0) {
            int32_t best_seat = -1;
            for (int32_t s = 0; s < rt->match->num_players; s++) {
                if (s == seat || rt->match->players[s].eliminated) continue;
                if (best_seat < 0 || rt->match->players[s].hp < rt->match->players[best_seat].hp) {
                    best_seat = s;
                }
            }
            if (best_seat >= 0 && rt->match->players[best_seat].hp < pl->hp) {
                int32_t lost = pl->hp - rt->match->players[best_seat].hp;
                int32_t max_c = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "max_count", lost);
                int32_t g = lost < max_c ? lost : max_c;
                pl->hp = rt->match->players[best_seat].hp;
                pl->gold += g;
                if (st->mark_count < SH_RULES_MAX_MARKS) {
                    st->marks[st->mark_count++] = (ShCommandMark){
                        .id = ++rt->next_effect_uid, .round = rt->match->round,
                        .heal_seat = best_seat, .heal_amount = lost
                    };
                }
            }
        } else if (strcmp(bf->key, "skill_take_shop_char") == 0 || strcmp(bf->key, "skill_gain_all_shop_char") == 0) {
            int32_t max_take = strcmp(bf->key, "skill_take_shop_char") == 0
                ? (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1) : SH_MATCH_SHOP_SLOTS;
            int32_t slots[SH_MATCH_SHOP_SLOTS], sc = 0;
            for (int32_t s = 0; s < SH_MATCH_SHOP_SLOTS; s++) {
                if (pl->shop[s].kind == SH_SLOT_CHESS && !pl->shop[s].bought && pl->shop[s].chess_idx >= 0) slots[sc++] = s;
            }
            if (sc > 1) sh_rng_shuffle_i32(&rt->rng_meta, slots, sc);
            for (int32_t k = 0; k < sc && k < max_take; k++) {
                mr_grant_chess(rt, seat, pl->shop[slots[k]].chess_idx, false);
                pl->shop[slots[k]].bought = 1;
            }
        } else if (strcmp(bf->key, "skill_sell_char_bond_layer") == 0 && piece) {
            int32_t tier = 1;
            if (rt->match->catalog && piece->chess_idx >= 0 && piece->chess_idx < rt->match->catalog->num_chess) {
                tier = rt->match->catalog->chess[piece->chess_idx].tier;
            }
            sh_match_sell(rt->match, seat, piece->uid);
            for (int32_t b = 0; b < rt->catalog->bond_count; b++) {
                if (st->bond_active_mask & (UINT32_C(1) << (unsigned)b)) {
                    sh_rules_add_layers(rt, seat, rt->catalog->bonds[b].bond_id, tier, true);
                }
            }
        } else if (strcmp(bf->key, "skill_trigger_garr_event") == 0 && piece) {
            ShGarrisonEvent ev_t = mr_parse_garrison_event(mr_bb_str(bf->bb_str, bf->bb_str_count, "event", "SERVER_GAIN"));
            sh_garrison_trigger_piece(rt, seat, piece->uid, ev_t, 0);
        } else if (strcmp(bf->key, "skill_gain_bond_char") == 0) {
            int32_t cnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
            const char *bond = mr_bb_str(bf->bb_str, bf->bb_str_count, "bond", "");
            for (int32_t k = 0; k < cnt; k++) {
                int32_t cid = mr_roll_chess_filtered(rt, pl->level, 0, bond, -1);
                if (cid >= 0) mr_grant_chess(rt, seat, cid, false);
            }
        } else if (strcmp(bf->key, "skill_mark_char_inst_tag") == 0 && piece) {
            if (st->mark_count < SH_RULES_MAX_MARKS) {
                ShCommandMark *mk = &st->marks[st->mark_count++];
                memset(mk, 0, sizeof(*mk));
                mk->id = ++rt->next_effect_uid;
                mk->round = rt->match->round;
                mk->uid = piece->uid;
                mr_copy_cstr(mk->tag, sizeof(mk->tag), mr_bb_str(bf->bb_str, bf->bb_str_count, "tag", ""));
            }
        } else if ((strcmp(bf->key, "skill_mark_pos_grow_use_cnt") == 0 ||
                    strcmp(bf->key, "skill_mark_pos_tag") == 0) && target) {
            if (st->mark_count < SH_RULES_MAX_MARKS) {
                ShCommandMark *mk = &st->marks[st->mark_count++];
                memset(mk, 0, sizeof(*mk));
                mk->id = ++rt->next_effect_uid;
                mk->round = rt->match->round;
                mk->row = target->row;
                mk->col = target->col;
                mr_copy_cstr(mk->tag, sizeof(mk->tag), mr_bb_str(bf->bb_str, bf->bb_str_count, "tag", ""));
            }
        } else if (strcmp(bf->key, "skill_transform_char_same_tier") == 0 && target &&
                   target->slot >= 0 && target->slot < SH_MATCH_SHOP_SLOTS) {
            ShShopSlot *sl = &pl->shop[target->slot];
            if (sl->kind == SH_SLOT_CHESS && !sl->bought && sl->chess_idx >= 0 &&
                rt->match->catalog && sl->chess_idx < rt->match->catalog->num_chess) {
                int32_t tier = rt->match->catalog->chess[sl->chess_idx].tier;
                int32_t repl = mr_roll_chess_filtered(rt, pl->level, tier, NULL, sl->chess_idx);
                if (repl >= 0) sl->chess_idx = repl;
            }
        } else if (strcmp(bf->key, "skill_cost_grow_per_use") == 0) {
            rec->current_cost += (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
        } else if (strcmp(bf->key, "skill_cost_round_grow_reset_on_use") == 0 ||
                   strcmp(bf->key, "skill_cost_reduce_on_buy_bond") == 0) {
            rec->current_cost = sk->cost;
        }
    }
    if (sk->avail_type == SH_BAND_AVAIL_COOLDOWN) {
        rec->ready_round = rt->match->round + (cd_override >= 0 ? cd_override : sk->avail_count);
    }
    rt->band_triggers++;
    sh_bonds_recompute_ext(rt, seat);
    return SH_MATCH_OK;
}

SH_API bool sh_band_open_skill_change_draft(ShMatchRulesRuntime *rt, int32_t seat, const char *choice_id) {
    if (!mr_valid_seat(rt, seat) || !choice_id) return false;
    if (strcmp(choice_id, "skill_change_1") != 0 && strcmp(choice_id, "skill_change_2") != 0) return false;
    sh_band_sync_command(rt, seat);
    ShRulesSeatState *st = &rt->seats[seat];
    if (!st->command.active || st->command.draft_count >= SH_BAND_MAX_COMMAND_DRAFTS) return false;
    const char *pool[SH_RULES_MAX_BANDS];
    int32_t pn = 0;
    for (int32_t i = 0; i < rt->catalog->band_count; i++) {
        const ShBandRuleDef *b = &rt->catalog->bands[i];
        if (b->skill_count == 0) continue;
        bool holds = false;
        for (int32_t j = 0; j < b->skill_count; j++) {
            if (strcmp(b->skills[j].effect_id, st->command.current_effect_id) == 0) holds = true;
        }
        if (holds) continue;
        const ShBandSkillDef *cur = &b->skills[0];
        for (int32_t step = 0; step < 16 && cur->next_effect_id[0]; step++) {
            if (!mr_skill_unlocked(rt, seat, cur)) break;
            const ShBandSkillDef *nxt = mr_find_skill_row(rt->catalog, cur->next_effect_id);
            if (!nxt) break;
            cur = nxt;
        }
        if (cur->type != SH_BAND_SKILL_ACTIVE && cur->type != SH_BAND_SKILL_PASSIVE) continue;
        pool[pn++] = cur->effect_id;
    }
    if (pn == 0) return false;
    int32_t idx[SH_RULES_MAX_BANDS];
    for (int32_t i = 0; i < pn; i++) idx[i] = i;
    if (pn > 1) sh_rng_shuffle_i32(&rt->rng_meta, idx, pn);
    int32_t take = strcmp(choice_id, "skill_change_1") == 0 ? 3 : 2;
    if (take > pn) take = pn;
    ShBandCommandDraft *dr = &st->command.drafts[st->command.draft_count++];
    memset(dr, 0, sizeof(*dr));
    snprintf(dr->id, sizeof(dr->id), "command.%u", ++rt->next_effect_uid);
    mr_copy_cstr(dr->choice_id, sizeof(dr->choice_id), choice_id);
    dr->card_count = take;
    for (int32_t i = 0; i < take; i++) mr_copy_cstr(dr->cards[i], SH_RULES_ID_MAX, pool[idx[i]]);
    return true;
}

SH_API ShMatchErr sh_band_pick_command_draft(ShMatchRulesRuntime *rt, int32_t seat,
                                             const char *draft_id, int32_t idx) {
    if (!mr_valid_seat(rt, seat)) return SH_MATCH_ERR_INVALID_SEAT;
    ShRulesSeatState *st = &rt->seats[seat];
    if (st->command.draft_count == 0) return SH_MATCH_ERR_BAD_TARGET;
    ShBandCommandDraft *dr = &st->command.drafts[0];
    if (draft_id && strcmp(dr->id, draft_id) != 0) return SH_MATCH_ERR_BAD_TARGET;
    if (idx < 0 || idx >= dr->card_count) return SH_MATCH_ERR_BAD_SLOT;
    const ShBandSkillDef *sk = mr_find_skill_row(rt->catalog, dr->cards[idx]);
    if (!sk) return SH_MATCH_ERR_BAD_TARGET;
    mr_copy_cstr(st->command.current_effect_id, sizeof(st->command.current_effect_id), sk->effect_id);
    mr_cmd_record(&st->command, sk, rt->match->round);
    st->command.swapped = true;
    for (int32_t i = 0; i + 1 < st->command.draft_count; i++) st->command.drafts[i] = st->command.drafts[i + 1];
    st->command.draft_count--;
    sh_band_sync_command(rt, seat);
    return SH_MATCH_OK;
}

static const ShBandRuleDef *mr_find_skill_owner_band(const ShMatchRulesCatalog *cat, const char *effect_id) {
    if (!cat || !effect_id || !*effect_id) return NULL;
    for (int32_t i = 0; i < cat->band_count; i++) {
        for (int32_t j = 0; j < cat->bands[i].skill_count; j++) {
            if (strcmp(cat->bands[i].skills[j].effect_id, effect_id) == 0) {
                return &cat->bands[i];
            }
        }
    }
    return NULL;
}

SH_API size_t sh_band_emit_command_json(const ShMatchRulesRuntime *rt, int32_t seat, bool gated,
                                        char *buf, size_t cap) {
    if (!mr_valid_seat(rt, seat)) return 0u;
    const ShRulesSeatState *st = &rt->seats[seat];
    if (!st->command.active) return 0u;
    const ShBandSkillDef *sk = mr_find_skill_row(rt->catalog, st->command.current_effect_id);
    if (!sk) return 0u;

    const ShMatchPlayer *pl = &rt->match->players[seat];
    int32_t cur_round = rt->match->round;
    int32_t current_cost = sk->cost;
    int32_t used = 0;
    int32_t total_used = 0;
    int32_t ready_round = 0;
    for (int32_t i = 0; i < st->command.record_count; i++) {
        if (strcmp(st->command.records[i].effect_id, sk->effect_id) == 0) {
            current_cost = st->command.records[i].current_cost;
            used = (st->command.records[i].round == cur_round) ? st->command.records[i].used : 0;
            total_used = st->command.records[i].total_used;
            ready_round = st->command.records[i].ready_round;
            break;
        }
    }

    bool has_uses_left = (sk->avail_type == SH_BAND_AVAIL_ALL_LIMIT ||
                          sk->avail_type == SH_BAND_AVAIL_ROUND_RESET);
    int32_t uses_left = 0;
    if (sk->avail_type == SH_BAND_AVAIL_ALL_LIMIT) {
        uses_left = sk->avail_count - total_used;
        if (uses_left < 0) uses_left = 0;
    } else if (sk->avail_type == SH_BAND_AVAIL_ROUND_RESET) {
        uses_left = sk->avail_count - used;
        if (uses_left < 0) uses_left = 0;
    }
    int32_t cooldown = ready_round - cur_round;
    if (cooldown < 0) cooldown = 0;
    bool special_recruit = (sk->unusable_at_special_recruit && st->offer_count > 0);
    const char *reason = NULL;
    if (sk->type == SH_BAND_SKILL_NONE) reason = "locked";
    else if (sk->type != SH_BAND_SKILL_ACTIVE) reason = "passive";
    else if (cooldown > 0) reason = "cooldown";
    else if (has_uses_left && uses_left == 0) reason = "exhausted";
    else if (special_recruit) reason = "specialRecruit";
    else if (pl->gold < current_cost) reason = "funds";
    bool usable = (reason == NULL && !gated);

    const ShBandRuleDef *owner = mr_find_skill_owner_band(rt->catalog, sk->effect_id);
    const char *type_s = (sk->type == SH_BAND_SKILL_ACTIVE) ? "ACTIVE"
                         : (sk->type == SH_BAND_SKILL_PASSIVE) ? "PASSIVE" : "NONE";
    const char *avail_s = (sk->avail_type == SH_BAND_AVAIL_ROUND_RESET) ? "ROUND_RESET"
                          : (sk->avail_type == SH_BAND_AVAIL_ALL_LIMIT) ? "ALL_LIMIT"
                          : (sk->avail_type == SH_BAND_AVAIL_COOLDOWN) ? "COOLDOWN" : "DEFAULT";
    const char *tgt_s = (sk->type != SH_BAND_SKILL_ACTIVE) ? NULL
                        : (sk->target_type == SH_BAND_TGT_COMMON_CHESS) ? "COMMON_CHESS"
                        : (sk->target_type == SH_BAND_TGT_SHOP_SLOT) ? "SHOP_SLOT"
                        : (sk->target_type == SH_BAND_TGT_MAP_TILE) ? "MAP_TILE" : "NO_TARGET";

    MrJBuf jb = { .buf = buf, .cap = cap, .len = 0 };
    mrjb_puts(&jb, "{\"effectId\":"); mrjb_jstr(&jb, sk->effect_id);
    mrjb_puts(&jb, ",\"bandId\":");
    if (owner && owner->band_id[0]) mrjb_jstr(&jb, owner->band_id); else mrjb_puts(&jb, "null");
    mrjb_puts(&jb, ",\"iconId\":");
    if (owner && owner->icon_id[0]) mrjb_jstr(&jb, owner->icon_id); else mrjb_puts(&jb, "null");
    mrjb_puts(&jb, ",\"type\":"); mrjb_jstr(&jb, type_s);
    mrjb_puts(&jb, ",\"baseCost\":"); mrjb_int(&jb, sk->cost);
    mrjb_puts(&jb, ",\"currentCost\":"); mrjb_int(&jb, current_cost);
    mrjb_puts(&jb, ",\"availType\":"); mrjb_jstr(&jb, avail_s);
    mrjb_puts(&jb, ",\"usesLeft\":");
    if (has_uses_left) mrjb_int(&jb, uses_left); else mrjb_puts(&jb, "null");
    mrjb_puts(&jb, ",\"cooldown\":"); mrjb_int(&jb, cooldown);
    mrjb_puts(&jb, ",\"reason\":");
    if (reason) mrjb_jstr(&jb, reason); else mrjb_puts(&jb, "null");
    mrjb_puts(&jb, ",\"usable\":"); mrjb_puts(&jb, usable ? "true" : "false");
    mrjb_puts(&jb, ",\"unlockType\":"); mrjb_jstr(&jb, sk->unlock_type);
    mrjb_puts(&jb, ",\"unlockParam\":[");
    if (sk->unlock_param_a[0]) {
        mrjb_jstr(&jb, sk->unlock_param_a);
        if (sk->unlock_param_b != 0) {
            mrjb_putc(&jb, ',');
            char tmp_b[24];
            snprintf(tmp_b, sizeof(tmp_b), "%d", sk->unlock_param_b);
            mrjb_jstr(&jb, tmp_b);
        }
    }
    mrjb_puts(&jb, "],\"next\":");
    if (sk->next_effect_id[0]) mrjb_jstr(&jb, sk->next_effect_id); else mrjb_puts(&jb, "null");
    mrjb_puts(&jb, ",\"targetType\":");
    if (tgt_s) mrjb_jstr(&jb, tgt_s); else mrjb_puts(&jb, "null");
    mrjb_puts(&jb, ",\"targetFilterType\":");
    if (sk->target_filter[0]) mrjb_jstr(&jb, sk->target_filter); else mrjb_puts(&jb, "null");
    mrjb_puts(&jb, ",\"targetTip\":");
    if (sk->target_tip[0]) mrjb_jstr(&jb, sk->target_tip); else mrjb_puts(&jb, "null");
    mrjb_puts(&jb, ",\"desc\":"); mrjb_jstr(&jb, sk->desc);
    mrjb_puts(&jb, ",\"descRaw\":"); mrjb_jstr(&jb, sk->desc_raw[0] ? sk->desc_raw : sk->desc);
    mrjb_puts(&jb, ",\"targets\":[");
    if (sk->type == SH_BAND_SKILL_ACTIVE) {
        ShBandCommandTarget tgts[64];
        int32_t tn = sh_band_command_targets(rt, seat, tgts, 64);
        for (int32_t i = 0; i < tn; i++) {
            if (i > 0) mrjb_putc(&jb, ',');
            if (sk->target_type == SH_BAND_TGT_NO_TARGET) {
                mrjb_puts(&jb, "{}");
            } else if (sk->target_type == SH_BAND_TGT_COMMON_CHESS) {
                char tb[32];
                snprintf(tb, sizeof(tb), "{\"uid\":%u}", tgts[i].uid);
                mrjb_puts(&jb, tb);
            } else if (sk->target_type == SH_BAND_TGT_SHOP_SLOT) {
                mrjb_puts(&jb, "{\"slot\":");
                mrjb_int(&jb, tgts[i].slot);
                mrjb_putc(&jb, '}');
            } else if (sk->target_type == SH_BAND_TGT_MAP_TILE) {
                mrjb_puts(&jb, "{\"row\":");
                mrjb_int(&jb, tgts[i].row);
                mrjb_puts(&jb, ",\"col\":");
                mrjb_int(&jb, tgts[i].col);
                mrjb_putc(&jb, '}');
            }
        }
    }
    mrjb_puts(&jb, "]}");
    if (buf && cap > 0) buf[jb.len < cap ? jb.len : cap - 1] = '\0';
    return jb.len;
}

SH_API size_t sh_band_emit_command_draft_json(const ShMatchRulesRuntime *rt, int32_t seat,
                                              char *buf, size_t cap) {
    if (!mr_valid_seat(rt, seat)) return 0u;
    const ShRulesSeatState *st = &rt->seats[seat];
    if (!st->command.active || st->command.draft_count <= 0) return 0u;
    const ShBandCommandDraft *dr = &st->command.drafts[0];
    MrJBuf jb = { .buf = buf, .cap = cap, .len = 0 };
    mrjb_puts(&jb, "{\"id\":"); mrjb_jstr(&jb, dr->id);
    mrjb_puts(&jb, ",\"choiceId\":"); mrjb_jstr(&jb, dr->choice_id);
    mrjb_puts(&jb, ",\"cards\":[");
    for (int32_t i = 0; i < dr->card_count; i++) {
        if (i > 0) mrjb_putc(&jb, ',');
        const ShBandSkillDef *s = mr_find_skill_row(rt->catalog, dr->cards[i]);
        mrjb_puts(&jb, "{\"effectId\":"); mrjb_jstr(&jb, dr->cards[i]);
        mrjb_puts(&jb, ",\"desc\":"); mrjb_jstr(&jb, s ? s->desc : "");
        mrjb_puts(&jb, ",\"descRaw\":"); mrjb_jstr(&jb, (s && s->desc_raw[0]) ? s->desc_raw : (s ? s->desc : ""));
        mrjb_puts(&jb, ",\"cost\":"); mrjb_int(&jb, s ? s->cost : 0);
        mrjb_putc(&jb, '}');
    }
    mrjb_puts(&jb, "]}");
    if (buf && cap > 0) buf[jb.len < cap ? jb.len : cap - 1] = '\0';
    return jb.len;
}

static void mr_dispatch_band_buffs(ShMatchRulesRuntime *rt, int32_t seat, const char *band_id,
                                   const ShRuleBuff *buffs, int32_t buff_count,
                                   ShRuleHook hook, ShRuleEvent *ev) {
    ShMatchPlayer *pl = &rt->match->players[seat];
    ShRulesSeatState *st = &rt->seats[seat];

    for (int32_t i = 0; i < buff_count; i++) {
        const ShRuleBuff *bf = &buffs[i];
        const char *k = bf->key;

        if (hook == SH_RHOOK_PREP_END && strcmp(k, "prep_finish_char_bond_add_layer") == 0) {
            /* 华法琳: per distinct board tier, pick 1 random op -> its bonds +layer */
            int32_t layer = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "layer", 2);
            if (layer <= 0) continue;
            for (int32_t tier = 1; tier <= SH_MAX_TIERS; tier++) {
                int32_t cands[SH_MATCH_BOARD_SLOTS], cc = 0;
                for (int32_t u = 0; u < SH_MATCH_BOARD_SLOTS; u++) {
                    if (!pl->board[u].active || pl->board[u].kind != SH_PIECE_CHESS) continue;
                    int32_t ut = 1;
                    if (rt->match->catalog && pl->board[u].chess_idx >= 0 && pl->board[u].chess_idx < rt->match->catalog->num_chess) {
                        ut = rt->match->catalog->chess[pl->board[u].chess_idx].tier;
                    } else {
                        const ShChessRuleDef *cr = mr_chess_of_match_idx(rt, pl->board[u].chess_idx);
                        if (cr) ut = cr->tier;
                    }
                    if (ut == tier) cands[cc++] = u;
                }
                if (cc > 0) {
                    const ShMatchUnit *pick = &pl->board[cands[sh_rng_int(&rt->rng_meta, cc)]];
                    int32_t bs[8];
                    int32_t bn = mr_piece_bonds(rt, seat, pick, bs, 8);
                    for (int32_t b = 0; b < bn; b++) {
                        sh_rules_add_layers(rt, seat, rt->catalog->bonds[bs[b]].bond_id, layer, rt->catalog->regulation_layers);
                    }
                }
            }
            rt->band_triggers++;
        } else if (hook == SH_RHOOK_REFRESH && strcmp(k, "band_first_self_refresh_present_char") == 0) {
            /* 杜遥夜: first 2 manual refreshes/round -> >=count bond chess */
            if (st->round_refreshes > 2) continue;
            int32_t need = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
            const char *bond = mr_bb_str(bf->bb_str, bf->bb_str_count, "bond", "yanShip");
            int32_t have = 0;
            for (int32_t s = 0; s < SH_MATCH_SHOP_SLOTS; s++) {
                if (pl->shop[s].kind == SH_SLOT_CHESS && !pl->shop[s].bought &&
                    mr_chess_has_bond(rt, pl->shop[s].chess_idx, bond)) have++;
            }
            for (int32_t s = 0; s < SH_MATCH_SHOP_SLOTS && have < need; s++) {
                if (pl->shop[s].kind == SH_SLOT_CHESS && !pl->shop[s].bought &&
                    !mr_chess_has_bond(rt, pl->shop[s].chess_idx, bond)) {
                    int32_t cid = mr_roll_chess_filtered(rt, pl->level, 0, bond, -1);
                    if (cid >= 0) { pl->shop[s].chess_idx = (int16_t)cid; have++; }
                }
            }
            rt->band_triggers++;
        } else if (hook == SH_RHOOK_REFRESH && strcmp(k, "band_shop_refresh_copy_max_lv_char") == 0) {
            /* 梓兰: copy highest-tier shop chess into another slot, freeze copy */
            int32_t slots[SH_MATCH_SHOP_SLOTS], sc = 0;
            int32_t best_t = -1;
            for (int32_t s = 0; s < SH_MATCH_SHOP_SLOTS; s++) {
                if (pl->shop[s].kind == SH_SLOT_CHESS && !pl->shop[s].bought && pl->shop[s].chess_idx >= 0) {
                    slots[sc++] = s;
                    int32_t t = (rt->match->catalog && pl->shop[s].chess_idx < rt->match->catalog->num_chess)
                        ? rt->match->catalog->chess[pl->shop[s].chess_idx].tier : 1;
                    if (t > best_t) best_t = t;
                }
            }
            if (sc >= 2) {
                int32_t src = slots[0];
                for (int32_t j = 0; j < sc; j++) {
                    int32_t s = slots[j];
                    int32_t t = (rt->match->catalog && pl->shop[s].chess_idx < rt->match->catalog->num_chess)
                        ? rt->match->catalog->chess[pl->shop[s].chess_idx].tier : 1;
                    if (t == best_t) { src = s; break; }
                }
                int32_t dst = (slots[0] == src) ? slots[1] : slots[0];
                pl->shop[dst].chess_idx = pl->shop[src].chess_idx;
                pl->shop[dst].price = pl->shop[src].price;
                pl->shop[dst].locked = 1;
                rt->band_triggers++;
            }
        } else if (hook == SH_RHOOK_PREP_START && strcmp(k, "preparation_start_gain_chess_from_round") == 0) {
            int32_t r = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "round", -1);
            int32_t cnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
            const char *id = mr_bb_str(bf->bb_str, bf->bb_str_count, "chess",
                                       mr_bb_str(bf->bb_str, bf->bb_str_count, "chess_id", ""));
            if (rt->match->round == r && *id) {
                for (int32_t c = 0; c < cnt; c++) {
                    if (sh_rules_find_item(rt->catalog, id) >= 0) mr_grant_item(rt, seat, id);
                    else {
                        int32_t midx = mr_match_chess_idx_for_id(rt, id);
                        if (midx >= 0) mr_grant_chess(rt, seat, midx, mr_ends_with(id, "_b"));
                    }
                }
                rt->band_triggers++;
            }
        } else if (hook == SH_RHOOK_PREP_START && strcmp(k, "preparation_start_gain_chess_every_n_round") == 0) {
            int32_t n = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "round", 0);
            int32_t cnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
            const char *id = mr_bb_str(bf->bb_str, bf->bb_str_count, "chess", "");
            if (n > 0 && rt->match->round > 0 && rt->match->round % n == 0 && *id) {
                for (int32_t c = 0; c < cnt; c++) {
                    if (sh_rules_find_item(rt->catalog, id) >= 0) mr_grant_item(rt, seat, id);
                    else {
                        int32_t midx = mr_match_chess_idx_for_id(rt, id);
                        if (midx >= 0) mr_grant_chess(rt, seat, midx, false);
                    }
                }
                rt->band_triggers++;
            }
        } else if (hook == SH_RHOOK_INCOME && strcmp(k, "give_coin_in_round") == 0 && ev) {
            /* 老鲤: R1=0, R2=0, R3=15 */
            int32_t r = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "round", -1);
            if (rt->match->round == r) {
                int32_t coin = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "coin", 0);
                ev->income = coin > 0 ? coin : 0;
                rt->band_triggers++;
            }
        } else if (hook == SH_RHOOK_PREP_START && strcmp(k, "prep_start_gain_chess_from_pool_in_round") == 0) {
            int32_t r = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "round", -1);
            int32_t cnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
            const char *pool_id = mr_bb_str(bf->bb_str, bf->bb_str_count, "pool", "");
            if (rt->match->round == r) {
                int32_t pi = sh_rules_find_pool(rt->catalog, pool_id);
                int32_t exact_t = pi >= 0 ? rt->catalog->sp.pools[pi].tier : 0;
                const char *bond = pi >= 0 ? rt->catalog->sp.pools[pi].bond : "";
                bool gold = pi >= 0 ? rt->catalog->sp.pools[pi].golden : false;
                for (int32_t c = 0; c < cnt; c++) {
                    int32_t cid = mr_roll_chess_filtered(rt, pl->level, exact_t, bond, -1);
                    if (cid >= 0) mr_grant_chess(rt, seat, cid, gold);
                }
                rt->band_triggers++;
            }
        } else if (hook == SH_RHOOK_SPEND && strcmp(k, "band_coin_cost_gain_random_char_by_shop_level") == 0 && ev) {
            /* 绮良: every 20 gold spent -> random chess <= shop level */
            int32_t step = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "coin_cnt", 20);
            int32_t cnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
            if (step > 0 && ev->amount > 0) {
                int32_t acc = sh_rules_counter_inc(rt, seat, "band:kirara:acc", ev->amount);
                while (acc >= step) {
                    acc = sh_rules_counter_inc(rt, seat, "band:kirara:acc", -step);
                    for (int32_t c = 0; c < cnt; c++) {
                        int32_t cid = mr_roll_chess_filtered(rt, pl->level > 0 ? pl->level : 1, 0, NULL, -1);
                        if (cid >= 0) mr_grant_chess(rt, seat, cid, false);
                    }
                    rt->band_triggers++;
                }
            }
        } else if ((strcmp(k, "up_shop_next_refresh_must_present_bond_char") == 0 ||
                    strcmp(k, "shop_up_bond_refresh_once") == 0)) {
            /* 佩佩: level 2/4/6 arms special refresh preferring sargonShip */
            if (hook == SH_RHOOK_LEVEL_UP && ev) {
                char lvs[8][64];
                int32_t ln = mr_split_csv(mr_bb_str(bf->bb_str, bf->bb_str_count, "lvlist", "2,4,6"), lvs, 8);
                for (int32_t j = 0; j < ln; j++) {
                    if (atoi(lvs[j]) == ev->level) {
                        sh_rules_counter_inc(rt, seat, "band:pepe:special", 1);
                        st->special_refresh_charges++;
                        rt->band_triggers++;
                        break;
                    }
                }
            } else if (hook == SH_RHOOK_REFRESH && sh_rules_counter_get(rt, seat, "band:pepe:special") > 0) {
                sh_rules_counter_inc(rt, seat, "band:pepe:special", -1);
                if (st->special_refresh_charges > 0) st->special_refresh_charges--;
                st->special_refresh_flag = true;
                const char *bond = mr_bb_str(bf->bb_str, bf->bb_str_count, "bond", "sargonShip");
                for (int32_t s = 0; s < SH_MATCH_SHOP_SLOTS; s++) {
                    if (pl->shop[s].kind == SH_SLOT_CHESS && !pl->shop[s].bought &&
                        !mr_chess_has_bond(rt, pl->shop[s].chess_idx, bond)) {
                        int32_t cid = mr_roll_chess_filtered(rt, pl->level, 0, bond, -1);
                        if (cid >= 0) pl->shop[s].chess_idx = (int16_t)cid;
                    }
                }
                rt->band_triggers++;
            }
        } else if (hook == SH_RHOOK_ROUND_START && strcmp(k, "gain_bond_char_per_round") == 0) {
            /* 哈洛德: R4, R6, R8... grant victoriaShip */
            int32_t r0 = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "round", 4);
            int32_t every = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "preround", 2);
            int32_t cnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
            const char *bond = mr_bb_str(bf->bb_str, bf->bb_str_count, "bond", "victoriaShip");
            if (every < 1) every = 1;
            if (rt->match->round >= r0 && (rt->match->round - r0) % every == 0) {
                for (int32_t c = 0; c < cnt; c++) {
                    int32_t cid = mr_roll_chess_filtered(rt, pl->level, 0, bond, -1);
                    if (cid < 0) cid = mr_roll_chess_filtered(rt, 6, 0, bond, -1);
                    if (cid >= 0) mr_grant_chess(rt, seat, cid, false);
                }
                rt->band_triggers++;
            }
        } else if (strcmp(k, "first_buy_in_round_char_price_change") == 0 ||
                   strcmp(k, "round_buy_bond_char_price") == 0) {
            /* 休露丝: first kjeragShip bought each round costs 1 */
            const char *bond = mr_bb_str(bf->bb_str, bf->bb_str_count, "bond", "kjeragShip");
            if (hook == SH_RHOOK_PRICE && ev && ev->kind == SH_PIECE_CHESS &&
                mr_chess_has_bond(rt, ev->def_idx, bond) &&
                sh_rules_counter_get(rt, seat, "band:sciurus:r") != rt->match->round) {
                int32_t cap_p = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "price", 1);
                if (ev->price > cap_p) ev->price = cap_p;
                rt->band_triggers++;
            } else if (hook == SH_RHOOK_BUY && ev && ev->kind == SH_PIECE_CHESS &&
                       mr_chess_has_bond(rt, ev->def_idx, bond)) {
                sh_rules_counter_set(rt, seat, "band:sciurus:r", rt->match->round);
            }
        } else if (hook == SH_RHOOK_SPEND && strcmp(k, "band_cost_coin_reach_cnt_gain_chess_from_pool") == 0 && ev) {
            /* 潘格尼尼: every 55 gold spent -> elite lateranoShip T4+ */
            int32_t step = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "coin_cnt", 55);
            const char *pool_id = mr_bb_str(bf->bb_str, bf->bb_str_count, "pool", "pool_char_later");
            if (step > 0 && ev->amount > 0) {
                int32_t spent = sh_rules_counter_inc(rt, seat, "band:paganini:spent", ev->amount);
                int32_t due = spent / step;
                int32_t pi = sh_rules_find_pool(rt->catalog, pool_id);
                const char *bond = pi >= 0 ? rt->catalog->sp.pools[pi].bond : "lateranoShip";
                bool gold = pi >= 0 ? rt->catalog->sp.pools[pi].golden : true;
                while (sh_rules_counter_get(rt, seat, "band:paganini:done") < due) {
                    int32_t cid = mr_roll_chess_filtered(rt, 6, 0, bond, -1);
                    if (cid < 0 || !mr_grant_chess(rt, seat, cid, gold)) break;
                    sh_rules_counter_inc(rt, seat, "band:paganini:done", 1);
                    rt->band_triggers++;
                }
            }
        } else if (hook == SH_RHOOK_ROUND_START && strcmp(k, "round_start_bond_check_gain_layer") == 0) {
            /* 余: R8 start, if exactly 1 active bond -> +36, else each active +12 */
            int32_t r = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "round", 8);
            if (rt->match->round == r) {
                int32_t fc = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "factioncount", 1);
                int32_t c1 = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count1", 36);
                int32_t c2 = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count2", 12);
                int32_t act_cnt = 0;
                for (int32_t b = 0; b < rt->catalog->bond_count; b++) {
                    if (st->bond_active_mask & (UINT32_C(1) << (unsigned)b)) act_cnt++;
                }
                int32_t add = (act_cnt == fc) ? c1 : c2;
                for (int32_t b = 0; b < rt->catalog->bond_count; b++) {
                    if ((st->bond_active_mask & (UINT32_C(1) << (unsigned)b)) && !rt->catalog->bonds[b].no_stack) {
                        sh_rules_add_layers(rt, seat, rt->catalog->bonds[b].bond_id, add, true);
                    }
                }
                rt->band_triggers++;
            }
        } else if (hook == SH_RHOOK_LEVEL_UP && strcmp(k, "up_shop_add_special_goods") == 0) {
            /* 凯瑟琳: every level-up offers 3 items from pool_equip_kathe (mutation cell max once/match) */
            int32_t cnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 3);
            const char *pool_id = mr_bb_str(bf->bb_str, bf->bb_str_count, "pool", "pool_equip_kathe");
            bool is_cathy = (band_id && strcmp(band_id, "band_cathy") == 0);
            const char *excl[8];
            int32_t ec = 0;
            if (is_cathy && sh_rules_counter_get(rt, seat, "band:cathy:cellTaken") > 0) {
                excl[ec++] = "chess_item_5_08_e_a";
            }
            const char *ids[SH_RULES_MAX_OFFER_CARDS];
            int32_t ic = 0;
            for (int32_t j = 0; j < cnt && ic < SH_RULES_MAX_OFFER_CARDS; j++) {
                const char *iid = mr_roll_pool_item(rt, pool_id, pl->level, false, excl, ec);
                if (!iid) break;
                ids[ic++] = iid;
                if (ec < 8) excl[ec++] = iid;
            }
            if (ic > 0) {
                mr_push_offer(rt, seat, 2, is_cathy ? "band:band_cathy" : "band", ids, ic, 1, pl->level);
                rt->band_triggers++;
            }
        } else if (hook == SH_RHOOK_INCOME && strcmp(k, "coin_carry_over") == 0 && ev) {
            /* 坎诺特: leftover >= capital -> +min(max, floor(left/capital)*interest) */
            int32_t cap = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "capital", 5);
            int32_t intr = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "interest", 1);
            int32_t max_b = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "max", 1);
            if (cap > 0 && pl->gold >= cap) {
                int32_t bonus = (pl->gold / cap) * intr;
                if (bonus > max_b) bonus = max_b;
                if (bonus > 0) {
                    ev->income += bonus;
                    rt->band_triggers++;
                }
            }
        } else if (hook == SH_RHOOK_ROUND_START && strcmp(k, "round_start_activate_char_chess_effect_in_board") == 0) {
            /* 铃兰: trigger SERVER_GAIN of rightmost (then lowest row) board op with one */
            int32_t best_u = -1;
            for (int32_t u = 0; u < SH_MATCH_BOARD_SLOTS; u++) {
                if (!pl->board[u].active || pl->board[u].kind != SH_PIECE_CHESS) continue;
                const ShChessRuleDef *c = mr_chess_of_match_idx(rt, pl->board[u].chess_idx);
                if (!c) continue;
                bool has_gain = false;
                for (int32_t g = 0; g < c->garrison_count; g++) {
                    int32_t gi = sh_rules_find_garrison(rt->catalog, c->garrison_ids[g]);
                    if (gi >= 0 && rt->catalog->garrisons[gi].event_type == SH_GAR_EV_SERVER_GAIN) has_gain = true;
                }
                if (!has_gain) continue;
                if (best_u < 0 || pl->board[u].c > pl->board[best_u].c ||
                    (pl->board[u].c == pl->board[best_u].c && pl->board[u].r < pl->board[best_u].r)) {
                    best_u = u;
                }
            }
            if (best_u >= 0) {
                sh_garrison_trigger_piece(rt, seat, pl->board[best_u].uid, SH_GAR_EV_SERVER_GAIN, 0);
                rt->band_triggers++;
            }
        } else if (hook == SH_RHOOK_SOLD && strcmp(k, "first_sell_char_chess_exchange_char_chess_in_shop") == 0 && ev) {
            /* 巫恋: first normal op sold/round swapped with random shop chess (0 gold) */
            if (ev->kind == SH_PIECE_CHESS && mr_round_counter(rt, seat, "band:vodfox") < (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1)) {
                int32_t slots[SH_MATCH_SHOP_SLOTS], sc = 0;
                for (int32_t s = 0; s < SH_MATCH_SHOP_SLOTS; s++) {
                    if (pl->shop[s].kind == SH_SLOT_CHESS && !pl->shop[s].bought && pl->shop[s].chess_idx >= 0) slots[sc++] = s;
                }
                if (sc > 0) {
                    int32_t pick = slots[sh_rng_int(&rt->rng_meta, sc)];
                    int32_t shop_cid = pl->shop[pick].chess_idx;
                    if (mr_grant_chess(rt, seat, shop_cid, false)) {
                        pl->shop[pick].chess_idx = ev->def_idx;
                        ev->gain = 0;
                        mr_round_counter_bump(rt, seat, "band:vodfox", 1);
                        rt->band_triggers++;
                    }
                }
            }
        } else if (hook == SH_RHOOK_PREP_START && strcmp(k, "round_start_gain_char_chess_in_shop_every_n_round") == 0) {
            /* 松桐: even rounds free random shop chess */
            int32_t n = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "round", 2);
            int32_t cnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
            if (n > 0 && rt->match->round > 0 && rt->match->round % n == 0) {
                for (int32_t c = 0; c < cnt; c++) {
                    int32_t slots[SH_MATCH_SHOP_SLOTS], sc = 0;
                    for (int32_t s = 0; s < SH_MATCH_SHOP_SLOTS; s++) {
                        if (pl->shop[s].kind == SH_SLOT_CHESS && !pl->shop[s].bought && pl->shop[s].chess_idx >= 0) slots[sc++] = s;
                    }
                    if (sc == 0) break;
                    int32_t pick = slots[sh_rng_int(&rt->rng_meta, sc)];
                    if (mr_grant_chess(rt, seat, pl->shop[pick].chess_idx, false)) {
                        pl->shop[pick].bought = 1;
                        rt->band_triggers++;
                    }
                }
            }
        } else if (hook == SH_RHOOK_BUY && ev &&
                   (strcmp(k, "round_start_gain_coin_by_bond_char_chess_buy") == 0 ||
                    strcmp(k, "buy_bond_char_gain_coin") == 0)) {
            /* 玛恩纳: each kazimierzShip bought -> +1 pending gold next round (max 3/round) */
            const char *bond = mr_bb_str(bf->bb_str, bf->bb_str_count, "bond", "kazimierzShip");
            if (ev->kind == SH_PIECE_CHESS && mr_chess_has_bond(rt, ev->def_idx, bond)) {
                int32_t n = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
                int32_t max_c = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "max_count", 3);
                int32_t used = mr_round_counter(rt, seat, "band:mlynar");
                int32_t add = (used + n <= max_c) ? n : (max_c - used);
                if (add > 0) {
                    st->pending_funds += add;
                    mr_round_counter_bump(rt, seat, "band:mlynar", add);
                    rt->band_triggers++;
                }
            }
        } else if (hook == SH_RHOOK_REFRESH && strcmp(k, "refresh_shop_count_gain_coin_bond_char_chess") == 0) {
            /* 贾维: every 6 manual refreshes -> siracusaShip <= shop level (max 2/round; pauses at 5/6) */
            int32_t every = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "refresh_count", 6);
            int32_t max_c = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "max_count", 2);
            const char *bond = mr_bb_str(bf->bb_str, bf->bb_str_count, "bond", "siracusaShip");
            if (every > 0) {
                int32_t used_r = mr_round_counter(rt, seat, "band:chiave");
                int32_t cur_ref = sh_rules_counter_get(rt, seat, "band:chiave:refreshes");
                if (!(used_r >= max_c && ((cur_ref + 1) % every == 0))) {
                    int32_t next_ref = sh_rules_counter_inc(rt, seat, "band:chiave:refreshes", 1);
                    if (next_ref % every == 0) {
                        int32_t cid = mr_roll_chess_filtered(rt, pl->level, 0, bond, -1);
                        if (cid >= 0 && mr_grant_chess(rt, seat, cid, false)) {
                            mr_round_counter_bump(rt, seat, "band:chiave", 1);
                            rt->band_triggers++;
                        }
                    }
                }
            }
        } else if (hook == SH_RHOOK_PREP_START && strcmp(k, "preparation_start_add_special_goods_every_n_round") == 0) {
            /* 娜仁图亚: every 2 rounds offer 2 items from pool_equip_narant */
            int32_t n = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "round", 2);
            int32_t rcnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "refresh_cnt", 2);
            int32_t ccnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "choice_cnt", 1);
            const char *pool_id = mr_bb_str(bf->bb_str, bf->bb_str_count, "pool", "pool_equip_narant");
            if (n > 0 && rt->match->round > 0 && rt->match->round % n == 0) {
                const char *ids[SH_RULES_MAX_OFFER_CARDS];
                int32_t ic = 0;
                for (int32_t j = 0; j < rcnt && ic < SH_RULES_MAX_OFFER_CARDS; j++) {
                    const char *iid = mr_roll_pool_item(rt, pool_id, pl->level, false, ids, ic);
                    if (iid) ids[ic++] = iid;
                }
                if (ic > 0) {
                    mr_push_offer(rt, seat, 2, "band", ids, ic, ccnt, pl->level);
                    rt->band_triggers++;
                }
            }
        } else if (hook == SH_RHOOK_ROUND_START && strcmp(k, "auto_chess_change_map") == 0) {
            /* Touch (band_amedic): toggle medic devices based on golden count */
            for (int32_t j = 0; j < bf->bb_count; j++) {
                if (strchr(bf->bb[j].key, '#') && st->device_count < SH_RULES_MAX_DEVICE_OVERRIDES) {
                    mr_copy_cstr(st->devices[st->device_count].alias, sizeof(st->devices[0].alias), bf->bb[j].key);
                    st->devices[st->device_count].active = (bf->bb[j].val != 0.0);
                    st->device_count++;
                }
            }
            rt->band_triggers++;
        } else if (hook == SH_RHOOK_ROUND_START && strcmp(k, "round_start_all_player_change_enemy_2") == 0) {
            /* 鸭爵: record ducklord swap active for round >= p.round */
            int32_t r0 = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "round", 5);
            if (rt->match->round >= r0) {
                sh_rules_counter_set(rt, seat, "band:ducklord:active", 1);
                rt->band_triggers++;
            }
        } else if (hook == SH_RHOOK_ROUND_START && strcmp(k, "env_gbuff_new_with_verify") == 0) {
            /* Battle-side passive band (阿米娅/埃芒加德/克莱门莎/大帝/桑葚/休谟斯/卡莱莎/陈/夕/伊奥莱塔) */
            rt->band_triggers++;
        }
    }
}

/* =========================================================================
 * Section 3: All 115 Items, Consumables, Arts, Progress & Bond Emblems
 * ========================================================================= */

SH_API int32_t sh_item_morph_granted_bonds(const ShMatchRulesCatalog *cat,
                                           const char *const *item_ids, int32_t item_count,
                                           bool morph_plus_mode,
                                           int32_t *out_bond_indices, int32_t max_out) {
    if (!cat || !item_ids || item_count <= 0 || !out_bond_indices || max_out <= 0) return 0;
    if (!morph_plus_mode && item_count < 2) return 0;
    bool has_morph = false;
    for (int32_t i = 0; i < item_count; i++) {
        int32_t ii = sh_rules_find_item(cat, item_ids[i]);
        if (ii >= 0 && cat->items[ii].can_give_bond) { has_morph = true; break; }
    }
    if (!has_morph) return 0;
    int32_t cnt = 0;
    for (int32_t i = 0; i < item_count && cnt < max_out; i++) {
        int32_t ii = sh_rules_find_item(cat, item_ids[i]);
        if (ii < 0 || cat->items[ii].can_give_bond) continue;
        if (!cat->items[ii].give_bond_id[0]) continue;
        int32_t bi = sh_rules_find_bond(cat, cat->items[ii].give_bond_id);
        if (bi < 0) continue;
        bool dup = false;
        for (int32_t k = 0; k < cnt; k++) if (out_bond_indices[k] == bi) dup = true;
        if (!dup) {
            out_bond_indices[cnt++] = bi;
            if (morph_plus_mode) break;
        }
    }
    return cnt;
}

static int32_t mr_bond_tier_for(const ShBondRuleDef *b, int32_t count) {
    if (!b || b->threshold_count <= 0) return 0;
    if (b->downward) {
        int32_t max_c = b->max_count > 0 ? b->max_count : b->thresholds[0];
        return (count >= b->thresholds[0] && count <= max_c) ? 1 : 0;
    }
    int32_t t = 0;
    for (int32_t i = 0; i < b->threshold_count; i++) {
        if (count >= b->thresholds[i]) t++;
    }
    return t;
}

SH_API void sh_bonds_recompute_ext(ShMatchRulesRuntime *rt, int32_t seat) {
    if (!mr_valid_seat(rt, seat)) return;
    ShMatchPlayer *pl = &rt->match->players[seat];
    ShRulesSeatState *st = &rt->seats[seat];
    const ShMatchRulesCatalog *cat = rt->catalog;
    uint32_t prev_active = st->bond_active_mask;

    /* Collect distinct base chess on board and hand, plus elite count & deputShip variants */
    int32_t board_bases[SH_RULES_MAX_BONDS][SH_MATCH_BOARD_SLOTS];
    int32_t board_cnt[SH_RULES_MAX_BONDS] = {0};
    int32_t hand_bases[SH_RULES_MAX_BONDS][SH_MATCH_HAND_SLOTS];
    int32_t hand_cnt[SH_RULES_MAX_BONDS] = {0};
    int32_t dep_variants[SH_MATCH_BOARD_SLOTS];
    int32_t dep_var_cnt = 0;
    int32_t golden_on_board = 0;
    int32_t dep_idx = sh_rules_find_bond(cat, "deputShip");
    int32_t harm_idx = sh_rules_find_bond(cat, "maniShip");

    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        const ShMatchUnit *u = &pl->board[i];
        if (!u->active || u->kind != SH_PIECE_CHESS) continue;
        if (u->star >= 2) golden_on_board++;
        int32_t bs[8];
        int32_t bn = mr_piece_bonds(rt, seat, u, bs, 8);
        for (int32_t k = 0; k < bn; k++) {
            int32_t b = bs[k];
            if (b < 0 || b >= SH_RULES_MAX_BONDS) continue;
            bool seen = false;
            for (int32_t j = 0; j < board_cnt[b]; j++) if (board_bases[b][j] == u->chess_idx) seen = true;
            if (!seen && board_cnt[b] < SH_MATCH_BOARD_SLOTS) board_bases[b][board_cnt[b]++] = u->chess_idx;
            if (b == dep_idx) {
                int32_t vkey = (u->chess_idx << 2) | (u->star >= 2 ? 1 : 0);
                bool vseen = false;
                for (int32_t j = 0; j < dep_var_cnt; j++) if (dep_variants[j] == vkey) vseen = true;
                if (!vseen && dep_var_cnt < SH_MATCH_BOARD_SLOTS) dep_variants[dep_var_cnt++] = vkey;
            }
        }
    }
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        const ShMatchUnit *u = &pl->hand[i];
        if (!u->active || u->kind != SH_PIECE_CHESS) continue;
        int32_t bs[8];
        int32_t bn = mr_piece_bonds(rt, seat, u, bs, 8);
        for (int32_t k = 0; k < bn; k++) {
            int32_t b = bs[k];
            if (b < 0 || b >= SH_RULES_MAX_BONDS) continue;
            bool seen = false;
            for (int32_t j = 0; j < hand_cnt[b]; j++) if (hand_bases[b][j] == u->chess_idx) seen = true;
            if (!seen && hand_cnt[b] < SH_MATCH_HAND_SLOTS) hand_bases[b][hand_cnt[b]++] = u->chess_idx;
        }
    }

    int32_t raw[SH_RULES_MAX_BONDS] = {0};
    for (int32_t b = 0; b < cat->bond_count && b < SH_RULES_MAX_BONDS; b++) {
        if (rt->static_inactive_bond_mask & (UINT32_C(1) << (unsigned)b)) continue;
        const ShBondRuleDef *bd = &cat->bonds[b];
        int32_t c = 0;
        if (bd->count_mode == SH_BOND_MODE_BOARD_ALL_ELITE) {
            c = golden_on_board;
        } else if (bd->count_mode == SH_BOND_MODE_BOARD_AND_DECK) {
            c = board_cnt[b];
            for (int32_t j = 0; j < hand_cnt[b]; j++) {
                bool onb = false;
                for (int32_t x = 0; x < board_cnt[b]; x++) if (board_bases[b][x] == hand_bases[b][j]) onb = true;
                if (!onb) c++;
            }
        } else {
            c = board_cnt[b];
        }
        c += st->bond_count_bonus[b];
        raw[b] = c > 0 ? c : 0;
    }

    bool harmony_active = (harm_idx >= 0 && !(rt->static_inactive_bond_mask & (UINT32_C(1) << (unsigned)harm_idx)) &&
                           mr_bond_tier_for(&cat->bonds[harm_idx], raw[harm_idx]) >= 1);

    st->bond_active_mask = 0;
    st->bond_harmony_mask = 0;
    for (int32_t b = 0; b < cat->bond_count && b < SH_RULES_MAX_BONDS; b++) {
        if (rt->static_inactive_bond_mask & (UINT32_C(1) << (unsigned)b)) {
            st->bond_counts[b] = 0;
            st->bond_tiers[b] = 0;
            continue;
        }
        const ShBondRuleDef *bd = &cat->bonds[b];
        int32_t hbonus = (harmony_active && bd->is_core && board_cnt[b] >= 1) ? 1 : 0;
        int32_t count = raw[b] + hbonus;
        int32_t tier = mr_bond_tier_for(bd, count);
        if (b == dep_idx && tier >= 1) {
            int32_t variants = dep_var_cnt + st->bond_count_bonus[b];
            tier = 1;
            for (int32_t t = 1; t < bd->threshold_count; t++) {
                if (variants >= bd->thresholds[t]) tier = t + 1;
            }
        }
        st->bond_counts[b] = count;
        st->bond_tiers[b] = tier;
        if (tier >= 1) st->bond_active_mask |= (UINT32_C(1) << (unsigned)b);
        if (hbonus) st->bond_harmony_mask |= (UINT32_C(1) << (unsigned)b);
        if (b < SH_MATCH_MAX_BONDS) pl->bond_counts[b] = (uint8_t)(count > 255 ? 255 : count);
    }
    pl->bond_active_mask = st->bond_active_mask;

    if (st->bond_active_mask != prev_active && rt->dispatch_depth < SH_RULES_MAX_DISPATCH_DEPTH) {
        ShRuleEvent aev = { .round = rt->match->round };
        sh_match_rules_dispatch(rt, seat, SH_RHOOK_ACTIVE_BONDS, &aev);
    }
}

static int32_t mr_most_bond_mate(ShMatchRulesRuntime *rt, int32_t seat, const int32_t *bond_idxs,
                                 int32_t bond_cnt, int32_t min_count) {
    int32_t best_score = -1;
    int32_t cands[SH_MAX_PLAYER_CAPACITY], cc = 0;
    for (int32_t s = 0; s < rt->match->num_players; s++) {
        if (s == seat || rt->match->players[s].eliminated) continue;
        int32_t score = 0;
        for (int32_t k = 0; k < bond_cnt; k++) {
            if (bond_idxs[k] >= 0 && bond_idxs[k] < SH_RULES_MAX_BONDS) {
                score += rt->seats[s].bond_counts[bond_idxs[k]];
            }
        }
        if (score > best_score) {
            best_score = score;
            cands[0] = s;
            cc = 1;
        } else if (score == best_score) {
            cands[cc++] = s;
        }
    }
    if (cc == 0 || best_score < min_count) return -1;
    return cands[sh_rng_int(&rt->rng_meta, cc)];
}

static int32_t mr_roll_same_bond_chess(ShMatchRulesRuntime *rt, const int32_t *bond_idxs, int32_t bond_cnt,
                                       int32_t max_tier, const int32_t *exclude, int32_t excl_cnt) {
    if (!rt || bond_cnt <= 0) return -1;
    int32_t n = rt->match->catalog ? rt->match->catalog->num_chess : rt->catalog->chess_count;
    if (n > SH_MAX_CHESS_DEFS) n = SH_MAX_CHESS_DEFS;
    int32_t cands[SH_MAX_CHESS_DEFS], cc = 0;
    for (int32_t i = 0; i < n; i++) {
        bool skip = false;
        for (int32_t e = 0; e < excl_cnt; e++) if (exclude[e] == i) { skip = true; break; }
        if (skip) continue;
        int32_t tier = (rt->match->catalog && i < rt->match->catalog->num_chess)
            ? rt->match->catalog->chess[i].tier : 1;
        if (max_tier > 0 && tier > max_tier) continue;
        bool match = false;
        for (int32_t b = 0; b < bond_cnt; b++) {
            if (bond_idxs[b] >= 0 && bond_idxs[b] < rt->catalog->bond_count &&
                mr_chess_has_bond(rt, i, rt->catalog->bonds[bond_idxs[b]].bond_id)) {
                match = true;
                break;
            }
        }
        if (match) cands[cc++] = i;
    }
    if (cc == 0) return -1;
    return cands[sh_rng_int(&rt->rng_meta, cc)];
}

SH_API ShMatchErr sh_item_meta_on_equip(ShMatchRulesRuntime *rt, int32_t seat,
                                        const char *item_id, uint32_t item_uid,
                                        uint32_t target_uid, ShRuleEvent *ev) {
    if (!mr_valid_seat(rt, seat) || !item_id) return SH_MATCH_ERR_INVALID_ARG;
    ShMatchPlayer *pl = &rt->match->players[seat];
    if (pl->eliminated) return SH_MATCH_ERR_ELIMINATED;
    int32_t ii = sh_rules_find_item(rt->catalog, item_id);
    if (ii < 0) return SH_MATCH_ERR_BAD_TARGET;
    const ShItemRuleDef *it = &rt->catalog->items[ii];
    ShMatchUnit *target = mr_find_unit_loc(pl, target_uid, NULL, NULL);
    if (!target || target->kind != SH_PIECE_CHESS) return SH_MATCH_ERR_BAD_TARGET;

    if (ev) { ev->keep_item = false; ev->error_code = 0; }
    bool consumable_handled = false;

    for (int32_t i = 0; i < it->buff_count; i++) {
        const ShRuleBuff *bf = &it->buffs[i];
        const char *k = bf->key;

        if (strcmp(k, "equip_destory_gain_random_coin") == 0) {
            int32_t lo = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "min", 1);
            int32_t hi = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "max", lo);
            if (hi < lo) hi = lo;
            pl->gold += lo + (hi > lo ? sh_rng_int(&rt->rng_meta, hi - lo + 1) : 0);
            consumable_handled = true;
        } else if (strcmp(k, "use_equip_reward_char_chess_bond_layer") == 0 ||
                   strcmp(k, "use_equip_bond_layer") == 0) {
            int32_t layer = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "layer", 3);
            int32_t bs[8];
            int32_t bn = mr_piece_bonds(rt, seat, target, bs, 8);
            for (int32_t b = 0; b < bn; b++) {
                sh_rules_add_layers(rt, seat, rt->catalog->bonds[bs[b]].bond_id, layer, false);
            }
            consumable_handled = true;
        } else if (strcmp(k, "use_equip_reward_random_char_chess_in_shop") == 0 ||
                   strcmp(k, "use_equip_take_shop") == 0) {
            int32_t n = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
            for (int32_t c = 0; c < n; c++) {
                int32_t slots[SH_MATCH_SHOP_SLOTS], sc = 0;
                for (int32_t s = 0; s < SH_MATCH_SHOP_SLOTS; s++) {
                    if (pl->shop[s].kind == SH_SLOT_CHESS && !pl->shop[s].bought && pl->shop[s].chess_idx >= 0) slots[sc++] = s;
                }
                if (sc == 0) break;
                int32_t pick = slots[sh_rng_int(&rt->rng_meta, sc)];
                if (mr_grant_chess(rt, seat, pl->shop[pick].chess_idx, false)) {
                    pl->shop[pick].bought = 1;
                }
            }
            consumable_handled = true;
        } else if (strcmp(k, "gain_coin_when_round_start") == 0) {
            int32_t cnt = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
            ShRuleEffectRef *er = mr_add_effect(rt, seat, "effect:builtin_round_coin", it->name, false, false);
            if (er) er->param_int = cnt;
            consumable_handled = true;
        } else if (strcmp(k, "use_equip_reward_char_chess_with_same_bond") == 0 ||
                   strcmp(k, "equip_destory_first_bond_char") == 0) {
            int32_t n = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
            int32_t bs[8];
            int32_t bn = mr_piece_bonds(rt, seat, target, bs, 8);
            if (strcmp(k, "equip_destory_first_bond_char") == 0 && bn > 1) bn = 1;
            for (int32_t c = 0; c < n; c++) {
                int32_t cid = mr_roll_same_bond_chess(rt, bs, bn, pl->level, NULL, 0);
                if (cid >= 0) mr_grant_chess(rt, seat, cid, false);
            }
            consumable_handled = true;
        } else if (strcmp(k, "use_equip_gain_coin_when_next_round_start") == 0 ||
                   strcmp(k, "use_equip_next_gold") == 0) {
            rt->seats[seat].pending_funds += (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 2);
            consumable_handled = true;
        } else if (strcmp(k, "equip_destory_deployment_cnt_change") == 0 ||
                   strcmp(k, "equip_use_deploy") == 0) {
            int32_t cap = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 9);
            if (pl->deploy_cap < cap) pl->deploy_cap = cap;
            consumable_handled = true;
        } else if (strcmp(k, "use_equip_upgrade_char") == 0) {
            if (target->star >= 2) {
                if (ev) ev->error_code = SH_MATCH_ERR_BAD_TARGET;
                return SH_MATCH_ERR_BAD_TARGET;
            }
            target->star = 2;
            consumable_handled = true;
        } else if (strcmp(k, "equip_round_start_upgrade_char") == 0) {
            if (target->star >= 2) {
                if (ev) ev->error_code = SH_MATCH_ERR_BAD_TARGET;
                return SH_MATCH_ERR_BAD_TARGET;
            }
            if (ev) ev->keep_item = true;
            consumable_handled = true;
        } else if (strcmp(k, "use_equip_reward_char_chess") == 0 ||
                   strcmp(k, "use_equip_reward_same_tier") == 0) {
            int32_t owned = 0;
            for (int32_t u = 0; u < SH_MATCH_BOARD_SLOTS; u++)
                if (pl->board[u].active && pl->board[u].kind == SH_PIECE_CHESS && pl->board[u].star == 1 && pl->board[u].chess_idx == target->chess_idx) owned++;
            for (int32_t u = 0; u < SH_MATCH_HAND_SLOTS; u++)
                if (pl->hand[u].active && pl->hand[u].kind == SH_PIECE_CHESS && pl->hand[u].star == 1 && pl->hand[u].chess_idx == target->chess_idx) owned++;
            if (owned >= 2) {
                mr_grant_chess(rt, seat, target->chess_idx, false);
            } else if (strcmp(k, "use_equip_reward_same_tier") == 0) {
                int32_t tier = (rt->match->catalog && target->chess_idx < rt->match->catalog->num_chess)
                    ? rt->match->catalog->chess[target->chess_idx].tier : 1;
                int32_t cid = mr_roll_chess_filtered(rt, 6, tier, NULL, -1);
                if (cid >= 0) mr_grant_chess(rt, seat, cid, false);
            } else {
                int32_t bs[8];
                int32_t bn = mr_piece_bonds(rt, seat, target, bs, 8);
                int32_t cid = mr_roll_same_bond_chess(rt, bs, bn, 6, NULL, 0);
                if (cid >= 0) mr_grant_chess(rt, seat, cid, false);
            }
            consumable_handled = true;
        } else if (strcmp(k, "use_equip_reward_special_goods_char_chess") == 0 ||
                   strcmp(k, "use_equip_spe_goods_first_bond") == 0) {
            int32_t n = (int32_t)mr_bb_num(bf->bb, bf->bb_count,
                strcmp(k, "use_equip_spe_goods_first_bond") == 0 ? "option_count" : "refresh_cnt", 3);
            int32_t picks = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "select_count", 1);
            int32_t bs[8];
            int32_t bn = mr_piece_bonds(rt, seat, target, bs, 8);
            if (strcmp(k, "use_equip_spe_goods_first_bond") == 0 && bn > 1) bn = 1;
            int32_t picked[SH_RULES_MAX_OFFER_CARDS], pc = 0;
            const char *id_strs[SH_RULES_MAX_OFFER_CARDS];
            char tmp_ids[SH_RULES_MAX_OFFER_CARDS][SH_RULES_ID_MAX];
            for (int32_t c = 0; c < n && pc < SH_RULES_MAX_OFFER_CARDS; c++) {
                int32_t cid = mr_roll_same_bond_chess(rt, bs, bn, pl->level, picked, pc);
                if (cid < 0) break;
                picked[pc] = cid;
                const ShChessRuleDef *cr = mr_chess_of_match_idx(rt, cid);
                if (cr) mr_copy_cstr(tmp_ids[pc], SH_RULES_ID_MAX, cr->chess_id);
                else snprintf(tmp_ids[pc], SH_RULES_ID_MAX, "chess_%d", cid);
                id_strs[pc] = tmp_ids[pc];
                pc++;
            }
            if (pc > 0) mr_push_offer(rt, seat, 1, "item", id_strs, pc, picks, pl->level);
            consumable_handled = true;
        } else if (strcmp(k, "use_equip_recruit_new_char_and_give_char_to_player_most_bond") == 0 ||
                   strcmp(k, "equip_tier_recr_gift") == 0) {
            /* 信标: refuse DIY carrier; destroy target; offer same-tier; schedule gift (survives elimination) */
            const ShChessRuleDef *cr = mr_chess_of_match_idx(rt, target->chess_idx);
            if (cr && cr->is_diy) {
                if (ev) ev->error_code = SH_MATCH_ERR_BAD_TARGET;
                return SH_MATCH_ERR_BAD_TARGET;
            }
            int32_t tier = (rt->match->catalog && target->chess_idx < rt->match->catalog->num_chess)
                ? rt->match->catalog->chess[target->chess_idx].tier : 1;
            int32_t n = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "refresh_cnt", 2);
            int32_t bs[8];
            int32_t bn = mr_piece_bonds(rt, seat, target, bs, 8);
            int32_t orig_cid = target->chess_idx;
            bool orig_gold = target->star >= 2;
            target->active = 0;
            const char *id_strs[SH_RULES_MAX_OFFER_CARDS];
            char tmp_ids[SH_RULES_MAX_OFFER_CARDS][SH_RULES_ID_MAX];
            int32_t pc = 0;
            for (int32_t c = 0; c < n && pc < SH_RULES_MAX_OFFER_CARDS; c++) {
                int32_t cid = -1;
                for (int32_t t = tier; t >= 1 && cid < 0; t--) cid = mr_roll_chess_filtered(rt, 6, t, NULL, -1);
                if (cid >= 0) {
                    const ShChessRuleDef *nc = mr_chess_of_match_idx(rt, cid);
                    if (nc) mr_copy_cstr(tmp_ids[pc], SH_RULES_ID_MAX, nc->chess_id);
                    else snprintf(tmp_ids[pc], SH_RULES_ID_MAX, "chess_%d", cid);
                    id_strs[pc] = tmp_ids[pc];
                    pc++;
                }
            }
            if (pc > 0) mr_push_offer(rt, seat, 1, "item", id_strs, pc, 1, tier);
            int32_t to = mr_most_bond_mate(rt, seat, bs, bn, 0);
            if (to >= 0) {
                ShRuleEffectRef *er = mr_add_effect(rt, seat, "effect:builtin_gift", it->name, false, true);
                if (er) {
                    er->target_seat = to;
                    er->param_int = orig_cid | (orig_gold ? 0x10000 : 0);
                }
            }
            consumable_handled = true;
        } else if (strcmp(k, "equip_destory_gain_coin") == 0) {
            /* 定期存折 */
            char pkey[64];
            snprintf(pkey, sizeof(pkey), "passbook:%u", item_uid);
            int32_t pay = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "value", 0) + sh_rules_counter_get(rt, seat, pkey);
            if (pay > 0) pl->gold += pay;
            consumable_handled = true;
        } else if (strcmp(k, "use_equip_spe_goods_equip") == 0) {
            int32_t n = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "option_count", 3);
            int32_t picks = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "select_count", 1);
            const char *ids[SH_RULES_MAX_OFFER_CARDS];
            int32_t ic = 0;
            for (int32_t c = 0; c < n && ic < SH_RULES_MAX_OFFER_CARDS; c++) {
                const char *iid = mr_roll_item_by_tier(rt, 1, pl->level, ids, ic);
                if (iid) ids[ic++] = iid;
            }
            if (ic > 0) mr_push_offer(rt, seat, 2, "item", ids, ic, picks, pl->level);
            consumable_handled = true;
        } else if (strcmp(k, "equip_destory_skill_pool") == 0) {
            const char *ce = mr_bb_str(bf->bb_str, bf->bb_str_count, "choice_event", "skill_change_1");
            sh_band_open_skill_change_draft(rt, seat, ce);
            consumable_handled = true;
        } else if (strcmp(k, "use_equip_add_goods_rule_with_refresh_shop") == 0 ||
                   strcmp(k, "equip_use_main_bond") == 0) {
            int32_t bs[8];
            int32_t bn = mr_piece_bonds(rt, seat, target, bs, 8);
            if (strcmp(k, "equip_use_main_bond") == 0 && bn > 1) bn = 1;
            for (int32_t s = 0; s < pl->shop_chess_slots && s < SH_MATCH_SHOP_SLOTS; s++) {
                int32_t cid = mr_roll_same_bond_chess(rt, bs, bn, pl->level, NULL, 0);
                if (cid < 0) cid = mr_roll_chess_filtered(rt, pl->level, 0, NULL, -1);
                if (cid >= 0) {
                    pl->shop[s].kind = SH_SLOT_CHESS;
                    pl->shop[s].chess_idx = (int16_t)cid;
                    pl->shop[s].bought = 0;
                }
            }
            consumable_handled = true;
        }
    }

    /* Non-consumable / stat / morph / equip-passive item stays equipped on target */
    if (!consumable_handled || (ev && ev->keep_item)) {
        if (ev) ev->keep_item = true;
        int32_t midx = mr_match_item_idx_for_id(rt, item_id);
        if (midx >= 0 && target->item_count < SH_MATCH_MAX_EQUIP) {
            target->items[target->item_count++] = (int16_t)midx;
        }
    }
    rt->item_triggers++;
    sh_bonds_recompute_ext(rt, seat);
    return SH_MATCH_OK;
}

SH_API ShMatchErr sh_item_meta_on_art(ShMatchRulesRuntime *rt, int32_t seat,
                                      const char *item_id, uint32_t item_uid,
                                      uint32_t target_uid, ShRuleEvent *ev) {
    (void)item_uid;
    if (!mr_valid_seat(rt, seat) || !item_id) return SH_MATCH_ERR_INVALID_ARG;
    int32_t ii = sh_rules_find_item(rt->catalog, item_id);
    if (ii < 0) return SH_MATCH_ERR_BAD_TARGET;
    const ShItemRuleDef *it = &rt->catalog->items[ii];
    ShMatchPlayer *pl = &rt->match->players[seat];

    for (int32_t i = 0; i < it->buff_count; i++) {
        const char *k = it->buffs[i].key;
        if (strcmp(k, "trap_copy_front_char") == 0) {
            /* 画卷: copy target chess + unequipped copies of its items */
            ShMatchUnit *t = mr_find_unit_loc(pl, target_uid, NULL, NULL);
            if (!t || t->kind != SH_PIECE_CHESS) return SH_MATCH_ERR_BAD_TARGET;
            int16_t item_snap[SH_MATCH_MAX_EQUIP];
            uint8_t ic = t->item_count;
            memcpy(item_snap, t->items, sizeof(item_snap));
            ShMatchUnit *cp = mr_grant_chess(rt, seat, t->chess_idx, t->star >= 2);
            if (!cp) return SH_MATCH_ERR_HAND_FULL;
            for (uint8_t j = 0; j < ic && j < SH_MATCH_MAX_EQUIP; j++) {
                const ShItemRuleDef *ti = mr_item_of_match_idx(rt, item_snap[j]);
                if (ti) mr_grant_item(rt, seat, ti->id);
            }
            rt->item_triggers++;
            return SH_MATCH_OK;
        }
        if (strcmp(k, "trap_create_self_choice") == 0) {
            /* 教鞭: opens 3-card personal bounty choice */
            ShMatchErr err = sh_sp_offer_bounty_choice(rt, seat, item_id);
            if (ev) ev->error_code = (int32_t)err;
            if (err == SH_MATCH_OK) rt->item_triggers++;
            return err;
        }
    }
    return SH_MATCH_ERR_BAD_TARGET;
}

SH_API ShMatchErr sh_item_meta_on_destroy(ShMatchRulesRuntime *rt, int32_t seat,
                                          const char *item_id, uint32_t item_uid,
                                          bool by_player) {
    (void)item_uid;
    if (!mr_valid_seat(rt, seat) || !item_id) return SH_MATCH_ERR_INVALID_ARG;
    if (!by_player) return SH_MATCH_OK;
    int32_t ii = sh_rules_find_item(rt->catalog, item_id);
    if (ii < 0) return SH_MATCH_ERR_BAD_TARGET;
    const ShItemRuleDef *it = &rt->catalog->items[ii];
    for (int32_t i = 0; i < it->buff_count; i++) {
        if (strcmp(it->buffs[i].key, "trap_disney_special") == 0) {
            int32_t n = (int32_t)mr_bb_num(it->buffs[i].bb, it->buffs[i].bb_count, "count", 1);
            rt->match->players[seat].gold += n;
            /* Pass Art cyclically to next alive teammate */
            for (int32_t off = 1; off < rt->match->num_players; off++) {
                int32_t next = (seat + off) % rt->match->num_players;
                if (!rt->match->players[next].eliminated) {
                    mr_grant_item(rt, next, item_id);
                    break;
                }
            }
            rt->item_triggers++;
            return SH_MATCH_OK;
        }
    }
    return SH_MATCH_OK;
}

SH_API ShItemProgress sh_item_get_progress(const ShMatchRulesRuntime *rt, int32_t seat,
                                           const char *item_id, uint32_t item_uid) {
    ShItemProgress p = { .has_progress = false, .current = 0, .total = 0 };
    if (!mr_valid_seat(rt, seat) || !item_id) return p;
    int32_t ii = sh_rules_find_item(rt->catalog, item_id);
    if (ii < 0) return p;
    const ShItemRuleDef *it = &rt->catalog->items[ii];
    for (int32_t i = 0; i < it->buff_count; i++) {
        const char *k = it->buffs[i].key;
        if (strcmp(k, "sell_char_count_gain_equip_owner_bond") == 0 ||
            strcmp(k, "sell_char_count_gain_equip_owner_original") == 0) {
            int32_t total = (int32_t)mr_bb_num(it->buffs[i].bb, it->buffs[i].bb_count, "count", 8);
            if (total < 1) total = 1;
            char ckey[64];
            snprintf(ckey, sizeof(ckey), "pack:%u", item_uid);
            int32_t cur = sh_rules_counter_get(rt, seat, ckey);
            p.has_progress = true;
            p.current = cur > 0 ? cur : 0;
            p.total = total;
            return p;
        }
    }
    return p;
}

static void mr_dispatch_equipped_items(ShMatchRulesRuntime *rt, int32_t seat, ShRuleHook hook, ShRuleEvent *ev) {
    ShMatchPlayer *pl = &rt->match->players[seat];
    /* Snapshot (holder_uid, item_slot, item_idx) to safely handle mutation mid-walk */
    struct { uint32_t holder_uid; int32_t item_idx; uint32_t pseudo_uid; } snap[SH_MATCH_BOARD_SLOTS * SH_MATCH_MAX_EQUIP];
    int32_t sc = 0;
    for (int32_t u = 0; u < SH_MATCH_BOARD_SLOTS; u++) {
        if (!pl->board[u].active || pl->board[u].kind != SH_PIECE_CHESS) continue;
        for (int32_t k = 0; k < pl->board[u].item_count && k < SH_MATCH_MAX_EQUIP; k++) {
            snap[sc].holder_uid = pl->board[u].uid;
            snap[sc].item_idx = pl->board[u].items[k];
            snap[sc].pseudo_uid = (pl->board[u].uid << 4) | (uint32_t)k;
            sc++;
        }
    }
    for (int32_t u = 0; u < SH_MATCH_HAND_SLOTS && sc < SH_MATCH_BOARD_SLOTS * SH_MATCH_MAX_EQUIP; u++) {
        if (!pl->hand[u].active || pl->hand[u].kind != SH_PIECE_CHESS) continue;
        for (int32_t k = 0; k < pl->hand[u].item_count && k < SH_MATCH_MAX_EQUIP; k++) {
            snap[sc].holder_uid = pl->hand[u].uid;
            snap[sc].item_idx = pl->hand[u].items[k];
            snap[sc].pseudo_uid = (pl->hand[u].uid << 4) | (uint32_t)k;
            sc++;
        }
    }

    for (int32_t i = 0; i < sc; i++) {
        ShMatchUnit *holder = mr_find_unit_loc(pl, snap[i].holder_uid, NULL, NULL);
        if (!holder || !holder->active) continue;
        const ShItemRuleDef *it = mr_item_of_match_idx(rt, snap[i].item_idx);
        if (!it) continue;
        for (int32_t b = 0; b < it->buff_count; b++) {
            const ShRuleBuff *bf = &it->buffs[b];
            const char *k = bf->key;
            if (hook == SH_RHOOK_ROUND_START && strcmp(k, "equip_round_start_upgrade_char") == 0) {
                /* 博士投影 normal: remove self and promote holder */
                for (int32_t j = 0; j < holder->item_count; j++) {
                    if (holder->items[j] == snap[i].item_idx) {
                        for (int32_t x = j; x + 1 < holder->item_count; x++) holder->items[x] = holder->items[x + 1];
                        holder->item_count--;
                        break;
                    }
                }
                holder->star = 2;
                rt->item_triggers++;
            } else if (hook == SH_RHOOK_SOLD && ev && ev->kind == SH_PIECE_CHESS &&
                       (strcmp(k, "sell_char_count_gain_equip_owner_bond") == 0 ||
                        strcmp(k, "sell_char_count_gain_equip_owner_original") == 0)) {
                int32_t need = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 8);
                if (need < 1) need = 1;
                char ckey[64];
                snprintf(ckey, sizeof(ckey), "pack:%u", snap[i].pseudo_uid);
                if (sh_rules_counter_inc(rt, seat, ckey, 1) >= need) {
                    sh_rules_counter_set(rt, seat, ckey, 0);
                    if (strcmp(k, "sell_char_count_gain_equip_owner_original") == 0) {
                        mr_grant_chess(rt, seat, holder->chess_idx, false);
                    } else {
                        int32_t bs[8];
                        int32_t bn = mr_piece_bonds(rt, seat, holder, bs, 8);
                        int32_t cid = mr_roll_same_bond_chess(rt, bs, bn, pl->level, NULL, 0);
                        if (cid >= 0) mr_grant_chess(rt, seat, cid, false);
                    }
                    rt->item_triggers++;
                }
            } else if (hook == SH_RHOOK_BATTLE_RESULT && strcmp(k, "char_chess_transformation_equip") == 0) {
                /* 突变细胞: destroy holder, return all items including cell to hand, grant normal tier+1 */
                int32_t cur_t = (rt->match->catalog && holder->chess_idx < rt->match->catalog->num_chess)
                    ? rt->match->catalog->chess[holder->chess_idx].tier : 1;
                int32_t next_t = cur_t < 6 ? cur_t + 1 : 6;
                int16_t ret_items[SH_MATCH_MAX_EQUIP];
                uint8_t ret_cnt = holder->item_count;
                memcpy(ret_items, holder->items, sizeof(ret_items));
                holder->active = 0;
                for (uint8_t j = 0; j < ret_cnt && j < SH_MATCH_MAX_EQUIP; j++) {
                    const ShItemRuleDef *ri = mr_item_of_match_idx(rt, ret_items[j]);
                    if (ri) mr_grant_item(rt, seat, ri->id);
                }
                int32_t cid = mr_roll_chess_filtered(rt, 6, next_t, NULL, -1);
                if (cid >= 0) mr_grant_chess(rt, seat, cid, false);
                rt->item_triggers++;
            } else if (hook == SH_RHOOK_GAIN && ev && ev->kind == SH_PIECE_CHESS &&
                       strcmp(k, "equip_with_another_gain_coin_when_gain_char") == 0) {
                /* 天师古鼎: yanShip holder also carrying 炎国短刀 -> +count gold, max/round */
                const char *bond = mr_bb_str(bf->bb_str, bf->bb_str_count, "bond", "yanShip");
                char others[4][64];
                int32_t on = mr_split_csv(mr_bb_str(bf->bb_str, bf->bb_str_count, "other_equip", ""), others, 4);
                bool carries = false;
                for (int32_t j = 0; j < holder->item_count; j++) {
                    const ShItemRuleDef *oi = mr_item_of_match_idx(rt, holder->items[j]);
                    if (!oi) continue;
                    for (int32_t x = 0; x < on; x++) {
                        char ok[64];
                        mr_item_key_of(others[x], ok, sizeof(ok));
                        if (strcmp(oi->item_key, ok) == 0) carries = true;
                    }
                }
                if (carries && mr_chess_has_bond(rt, holder->chess_idx, bond)) {
                    char ckey[64];
                    snprintf(ckey, sizeof(ckey), "cauldron:%u:%d", snap[i].pseudo_uid, rt->match->round);
                    int32_t max_t = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "max", 3);
                    if (sh_rules_counter_get(rt, seat, ckey) < max_t) {
                        sh_rules_counter_inc(rt, seat, ckey, 1);
                        pl->gold += (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 2);
                        rt->item_triggers++;
                    }
                }
            } else if (hook == SH_RHOOK_PREP_END && strcmp(k, "prep_end_act_bond") == 0) {
                int32_t n = (int32_t)mr_bb_num(bf->bb, bf->bb_count, "count", 1);
                int32_t bs[8];
                int32_t bn = mr_piece_bonds(rt, seat, holder, bs, 8);
                for (int32_t x = 0; x < bn; x++) {
                    sh_rules_add_layers(rt, seat, rt->catalog->bonds[bs[x]].bond_id, n, true);
                }
                rt->item_triggers++;
            }
        }
    }
}

/* =========================================================================
 * Section 4: All 249 Garrisons (驻守/特质) & Add-on Bond Meta
 * ========================================================================= */

SH_API int32_t sh_garrison_invest_repeat(const ShMatchRulesRuntime *rt, int32_t seat) {
    if (!mr_valid_seat(rt, seat)) return 1;
    int32_t bi = sh_rules_find_bond(rt->catalog, "investShip");
    if (bi < 0) return 1;
    if ((rt->seats[seat].bond_active_mask & (UINT32_C(1) << (unsigned)bi)) == 0) return 1;
    return rt->seats[seat].layers[bi] >= 100 ? 3 : 2;
}

SH_API bool sh_garrison_is_supported(const ShGarrisonRuleDef *g) {
    if (!g) return false;
    if (g->event_type == SH_GAR_EV_IN_BATTLE) return true; /* battle-side engine handles all IN_BATTLE garrisons */
    const char *k = g->effect_key;
    static const char *const kServerKeys[] = {
        "SERVER_GAIN_CHAR", "SERVER_ADD_BOND_ACTIVATED_RANDOM", "SERVER_ADD_BOND_FRONT_ALL_LAYER",
        "SERVER_ADD_BOND", "SERVER_ADD_BOND_CHESS_ALL", "SERVER_ADD_BOND_METHOD",
        "SERVER_ADD_MULTIPLE_BOND", "SERVER_ADD_BOND_ACTIVATED_MOST_LAYER",
        "SERVER_ADD_ACT_BOND_DIFF_LV_MOST_LAYER", "SERVER_ADD_BOND_IN_HAND",
        "SERVER_ADD_BOND_POSITION", "SERVER_ADD_BOND_ROUND_COIN_COST",
        "SERVER_ADD_REFRESH_CNT_MULTIPLIER_BOND_LAYER", "SERVER_GAIN_BOND_LAYER_BY_REFRESH_CNT",
        "SERVER_CHESS_PRICE", "SERVER_GAIN_EQUIP", "SERVER_GAIN_FREE_REFRESH_COUNT",
        "SERVER_GAIN_RANDOM_EQUIP_CHESS_IN_POOL", "SERVER_POOL_EQUIP", "SERVER_POOL_CHAR",
        "SERVER_MOST_BOND", "SERVER_ONCE_GOLD", "SERVER_ONCE_GOLD_WITH_BOND_CONDITION",
        "SERVER_SELL_CHESS_GAIN_SPECIAL_GOODS", "SERVER_TRIGGER_ANOTHER", "SERVER_TRIGGER_FRONT_COUNT",
        "SERVER_FRONT_SAME_EFFECT_PREP_FIN", "SERVER_FRONT_SAME_EFFECT_PREP_START",
        "SERVER_SELF_SELL_PRICE_DELTA", "SERVER_SELF_SELL_PRICE_FIXED", "SERVER_GAIN_RANDOM_EQUIP",
        "SERVER_GAIN_SPECIAL_REFRESH_BOND_CHAR", "SERVER_UPGRADE_SELF_EQUIP",
        "SERVER_ADD_BOND_UPGRADE_LAYER", "SERVER_GAIN_FREE_REFRESH_UPGRADE_COUNT",
        "SERVER_ADD_ACTIVATED_BOND_BY_ALIVE_CHAR", "SERVER_CONVERT_TEMP_BOND",
        "SERVER_CONVERT_TEMP_BOND_BY_BOND_CHAR", "SERVER_ADD_BOND_BOARD_SELL_PRICE",
        "SERVER_ADD_BOND_POSITION_COUNT_SELL_PRICE", "SERVER_ADD_BOND_BOARD_EQUIP_CHAR"
    };
    for (size_t i = 0; i < sizeof(kServerKeys) / sizeof(kServerKeys[0]); i++) {
        if (strcmp(k, kServerKeys[i]) == 0) return true;
    }
    return false;
}

static int32_t mr_top_active_bond(const ShMatchRulesRuntime *rt, int32_t seat) {
    int32_t best = -1, bl = -1;
    const ShRulesSeatState *st = &rt->seats[seat];
    for (int32_t b = 0; b < rt->catalog->bond_count && b < SH_RULES_MAX_BONDS; b++) {
        if ((st->bond_active_mask & (UINT32_C(1) << (unsigned)b)) == 0) continue;
        if (rt->catalog->regulation_layers && rt->catalog->bonds[b].no_stack) continue;
        if (st->layers[b] > bl) { bl = st->layers[b]; best = b; }
    }
    return best;
}

static int32_t mr_same_row_count(const ShMatchPlayer *pl, int32_t row) {
    if (row < 0) return 0;
    int32_t cnt = 0;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (pl->board[i].active && pl->board[i].kind == SH_PIECE_CHESS && pl->board[i].r == row) cnt++;
    }
    return cnt;
}

static int32_t mr_distinct_tiers_for_bond(const ShMatchRulesRuntime *rt, int32_t seat, int32_t bond_idx) {
    const ShMatchPlayer *pl = &rt->match->players[seat];
    uint32_t tier_mask = 0;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (!pl->board[i].active || pl->board[i].kind != SH_PIECE_CHESS) continue;
        int32_t bs[8];
        int32_t bn = mr_piece_bonds(rt, seat, &pl->board[i], bs, 8);
        bool has = false;
        for (int32_t k = 0; k < bn; k++) if (bs[k] == bond_idx) has = true;
        if (has) {
            int32_t t = (rt->match->catalog && pl->board[i].chess_idx < rt->match->catalog->num_chess)
                ? rt->match->catalog->chess[pl->board[i].chess_idx].tier : 1;
            if (t >= 1 && t <= 6) tier_mask |= (UINT32_C(1) << (unsigned)t);
        }
    }
    int32_t cnt = 0;
    for (int32_t t = 1; t <= 6; t++) if (tier_mask & (UINT32_C(1) << (unsigned)t)) cnt++;
    return cnt;
}

static void mr_exec_garrison(ShMatchRulesRuntime *rt, int32_t seat, const ShGarrisonRuleDef *g,
                             ShMatchUnit *self, int32_t where, ShRuleEvent *ev) {
    ShMatchPlayer *pl = &rt->match->players[seat];
    ShRulesSeatState *st = &rt->seats[seat];
    const char *k = g->effect_key;

    /* Row condition check */
    if (strcmp(mr_bb_str(g->bb_str, g->bb_str_count, "conditionkey", ""), "character_same_row") == 0) {
        int32_t need = (int32_t)mr_bb_num(g->bb, g->bb_count, "check_count", 3);
        if (!self || where != 0 || mr_same_row_count(pl, self->r) < need) return;
    }

    if (strcmp(k, "SERVER_CHESS_PRICE") == 0 && ev) {
        int32_t disc = (int32_t)mr_bb_num(g->bb, g->bb_count, "price", 0);
        ev->price = ev->price > disc ? ev->price - disc : 0;
    } else if (strcmp(k, "SERVER_GAIN_CHAR") == 0) {
        int32_t cnt = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
        int32_t midx = mr_match_chess_idx_for_id(rt, mr_bb_str(g->bb_str, g->bb_str_count, "chess", ""));
        for (int32_t i = 0; i < cnt && midx >= 0; i++) mr_grant_chess(rt, seat, midx, false);
    } else if (strcmp(k, "SERVER_ADD_BOND") == 0) {
        char blist[8][64];
        int32_t bn = mr_split_csv(mr_bb_str(g->bb_str, g->bb_str_count, "bond", ""), blist, 8);
        int32_t n = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
        for (int32_t i = 0; i < bn; i++) sh_rules_add_layers(rt, seat, blist[i], n, g->require_active);
    } else if (strcmp(k, "SERVER_ADD_BOND_CHESS_ALL") == 0 && self) {
        int32_t n = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
        int32_t bs[8];
        int32_t bn = mr_piece_bonds(rt, seat, self, bs, 8);
        for (int32_t i = 0; i < bn; i++) {
            sh_rules_add_layers(rt, seat, rt->catalog->bonds[bs[i]].bond_id, n, g->require_active);
        }
    } else if (strcmp(k, "SERVER_ADD_MULTIPLE_BOND") == 0) {
        char blist[8][64], clist[8][64];
        int32_t bn = mr_split_csv(mr_bb_str(g->bb_str, g->bb_str_count, "bond", ""), blist, 8);
        int32_t cn = mr_split_csv(mr_bb_str(g->bb_str, g->bb_str_count, "count", ""), clist, 8);
        for (int32_t i = 0; i < bn; i++) {
            int32_t n = (i < cn) ? atoi(clist[i]) : (cn > 0 ? atoi(clist[cn - 1]) : 1);
            sh_rules_add_layers(rt, seat, blist[i], n, g->require_active);
        }
    } else if (strcmp(k, "SERVER_ADD_BOND_METHOD") == 0) {
        char blist[8][64];
        int32_t bn = mr_split_csv(mr_bb_str(g->bb_str, g->bb_str_count, "bond", ""), blist, 8);
        int32_t multi = (int32_t)mr_bb_num(g->bb, g->bb_count, "multi", 1);
        bool has_max = mr_bb_has_num(g->bb, g->bb_count, "max");
        int32_t cap_v = has_max ? (int32_t)mr_bb_num(g->bb, g->bb_count, "max", 0) : 0;
        const char *m = mr_bb_str(g->bb_str, g->bb_str_count, "add_method", "");
        if (strcmp(m, "same_bond_diff_lv") == 0) {
            for (int32_t i = 0; i < bn; i++) {
                int32_t bi = sh_rules_find_bond(rt->catalog, blist[i]);
                if (bi < 0) continue;
                int32_t val = mr_distinct_tiers_for_bond(rt, seat, bi) * multi;
                if (has_max && val > cap_v) val = cap_v;
                sh_rules_add_layers(rt, seat, blist[i], val, g->require_active);
            }
        } else {
            int32_t base = 0;
            if (strcmp(m, "shoplv") == 0) base = pl->level;
            else if (strcmp(m, "round_gain_char") == 0) base = st->round_gained_chess;
            else if (strcmp(m, "hand_count") == 0) {
                for (int32_t u = 0; u < SH_MATCH_HAND_SLOTS; u++)
                    if (pl->hand[u].active && pl->hand[u].kind == SH_PIECE_CHESS) base++;
            } else if (strcmp(m, "same_row") == 0 && self && where == 0) {
                base = mr_same_row_count(pl, self->r);
            }
            int32_t val = base * multi;
            if (has_max && val > cap_v) val = cap_v;
            for (int32_t i = 0; i < bn; i++) sh_rules_add_layers(rt, seat, blist[i], val, g->require_active);
        }
    } else if (strcmp(k, "SERVER_ADD_BOND_ACTIVATED_RANDOM") == 0) {
        int32_t act[SH_RULES_MAX_BONDS], ac = 0;
        for (int32_t b = 0; b < rt->catalog->bond_count; b++) {
            if (st->bond_active_mask & (UINT32_C(1) << (unsigned)b)) act[ac++] = b;
        }
        int32_t rc = (int32_t)mr_bb_num(g->bb, g->bb_count, "rand_count", 1);
        int32_t n = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
        for (int32_t i = 0; i < rc && ac > 0; i++) {
            int32_t b = act[sh_rng_int(&rt->rng_meta, ac)];
            sh_rules_add_layers(rt, seat, rt->catalog->bonds[b].bond_id, n, true);
        }
    } else if (strcmp(k, "SERVER_ADD_BOND_ACTIVATED_MOST_LAYER") == 0) {
        int32_t b = mr_top_active_bond(rt, seat);
        if (b >= 0) sh_rules_add_layers(rt, seat, rt->catalog->bonds[b].bond_id, (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1), true);
    } else if (strcmp(k, "SERVER_ADD_ACT_BOND_DIFF_LV_MOST_LAYER") == 0) {
        int32_t b = mr_top_active_bond(rt, seat);
        if (b >= 0) {
            int32_t dt = mr_distinct_tiers_for_bond(rt, seat, b);
            sh_rules_add_layers(rt, seat, rt->catalog->bonds[b].bond_id, dt * (int32_t)mr_bb_num(g->bb, g->bb_count, "multi", 1), true);
        }
    } else if (strcmp(k, "SERVER_ADD_BOND_IN_HAND") == 0) {
        int32_t n = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
        for (int32_t u = 0; u < SH_MATCH_HAND_SLOTS; u++) {
            if (!pl->hand[u].active || pl->hand[u].kind != SH_PIECE_CHESS) continue;
            int32_t bs[8];
            int32_t bn = mr_piece_bonds(rt, seat, &pl->hand[u], bs, 8);
            for (int32_t i = 0; i < bn; i++) sh_rules_add_layers(rt, seat, rt->catalog->bonds[bs[i]].bond_id, n, true);
        }
    } else if (strcmp(k, "SERVER_ADD_BOND_POSITION") == 0 && self && where == 0) {
        int32_t n = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
        bool behind = strcmp(mr_bb_str(g->bb_str, g->bb_str_count, "dir", "front"), "behind") == 0;
        ShMatchUnit *other = mr_front_or_behind(pl, self, behind ? -1 : 1);
        ShMatchUnit *tgts[2] = { self, (other && other->uid != self->uid) ? other : NULL };
        for (int32_t t = 0; t < 2; t++) {
            if (!tgts[t]) continue;
            int32_t bs[8];
            int32_t bn = mr_piece_bonds(rt, seat, tgts[t], bs, 8);
            for (int32_t i = 0; i < bn; i++) sh_rules_add_layers(rt, seat, rt->catalog->bonds[bs[i]].bond_id, n, true);
        }
    } else if (strcmp(k, "SERVER_ADD_BOND_FRONT_ALL_LAYER") == 0 && self && where == 0) {
        int32_t n = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
        for (int32_t u = 0; u < SH_MATCH_BOARD_SLOTS; u++) {
            const ShMatchUnit *p = &pl->board[u];
            if (!p->active || p->kind != SH_PIECE_CHESS) continue;
            bool ahead = (self->dir == SH_DIR_UP && p->c == self->c && p->r > self->r) ||
                         (self->dir == SH_DIR_DOWN && p->c == self->c && p->r < self->r) ||
                         (self->dir == SH_DIR_LEFT && p->r == self->r && p->c < self->c) ||
                         (self->dir == SH_DIR_RIGHT && p->r == self->r && p->c > self->c);
            if (ahead) {
                int32_t bs[8];
                int32_t bn = mr_piece_bonds(rt, seat, p, bs, 8);
                for (int32_t i = 0; i < bn; i++) sh_rules_add_layers(rt, seat, rt->catalog->bonds[bs[i]].bond_id, n, true);
            }
        }
    } else if (strcmp(k, "SERVER_ADD_BOND_ROUND_COIN_COST") == 0) {
        int32_t per = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
        int32_t lyr = (int32_t)mr_bb_num(g->bb, g->bb_count, "layer", 1);
        if (per < 1) per = 1;
        int32_t n = (st->round_spent / per) * lyr;
        if (mr_bb_has_num(g->bb, g->bb_count, "max")) {
            int32_t mx = (int32_t)mr_bb_num(g->bb, g->bb_count, "max", 0);
            if (n > mx) n = mx;
        }
        char blist[8][64];
        int32_t bn = mr_split_csv(mr_bb_str(g->bb_str, g->bb_str_count, "bond", ""), blist, 8);
        for (int32_t i = 0; i < bn; i++) sh_rules_add_layers(rt, seat, blist[i], n, g->require_active);
    } else if (strcmp(k, "SERVER_ADD_REFRESH_CNT_MULTIPLIER_BOND_LAYER") == 0) {
        int32_t mult = (int32_t)mr_bb_num(g->bb, g->bb_count, "multiplier", 1);
        int32_t mx = (int32_t)mr_bb_num(g->bb, g->bb_count, "max_layer", 0);
        int32_t n = st->round_refreshes * mult;
        if (mx > 0 && n > mx) n = mx;
        char blist[8][64];
        int32_t bn = mr_split_csv(mr_bb_str(g->bb_str, g->bb_str_count, "bond", ""), blist, 8);
        for (int32_t i = 0; i < bn; i++) sh_rules_add_layers(rt, seat, blist[i], n, g->require_active);
    } else if (strcmp(k, "SERVER_GAIN_BOND_LAYER_BY_REFRESH_CNT") == 0 && self && (!ev || !ev->trigger)) {
        /* 拉普兰德: per-copy first manual refresh of round */
        ShPieceMetaState *pm = mr_piece_meta_get(st, self->uid, true);
        if (pm) {
            if (pm->refresh_round != rt->match->round) {
                pm->refresh_round = rt->match->round;
                pm->refresh_witnessed = 0;
            }
            pm->refresh_witnessed++;
            int32_t need = (int32_t)mr_bb_num(g->bb, g->bb_count, "refresh_cnt", 1);
            if (pm->refresh_witnessed == need) {
                int32_t lyr = (int32_t)mr_bb_num(g->bb, g->bb_count, "layer", 4);
                char blist[8][64];
                int32_t bn = mr_split_csv(mr_bb_str(g->bb_str, g->bb_str_count, "bond", ""), blist, 8);
                for (int32_t i = 0; i < bn; i++) sh_rules_add_layers(rt, seat, blist[i], lyr, g->require_active);
            }
        }
    } else if (strcmp(k, "SERVER_GAIN_EQUIP") == 0) {
        int32_t cnt = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
        const char *iid = mr_bb_str(g->bb_str, g->bb_str_count, "chess", "");
        for (int32_t i = 0; i < cnt && *iid; i++) mr_grant_item(rt, seat, iid);
    } else if (strcmp(k, "SERVER_GAIN_FREE_REFRESH_COUNT") == 0) {
        pl->free_refreshes += (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
    } else if (strcmp(k, "SERVER_GAIN_RANDOM_EQUIP_CHESS_IN_POOL") == 0) {
        char rlist[16][64];
        int32_t rn = mr_split_csv(mr_bb_str(g->bb_str, g->bb_str_count, "round_list", ""), rlist, 16);
        bool ok = (rn == 0);
        for (int32_t i = 0; i < rn; i++) if (atoi(rlist[i]) == rt->match->round) ok = true;
        if (ok) {
            int32_t cnt = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
            const char *pid = mr_bb_str(g->bb_str, g->bb_str_count, "pool", "");
            for (int32_t i = 0; i < cnt; i++) {
                const char *iid = mr_roll_pool_item(rt, pid, pl->level, false, NULL, 0);
                if (iid) mr_grant_item(rt, seat, iid);
            }
        }
    } else if (strcmp(k, "SERVER_POOL_EQUIP") == 0) {
        int32_t cnt = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
        const char *pid = mr_bb_str(g->bb_str, g->bb_str_count, "pool", "");
        bool gold = mr_ends_with(g->garrison_id, "_b");
        for (int32_t i = 0; i < cnt; i++) {
            const char *iid = mr_roll_pool_item(rt, pid, pl->level, gold, NULL, 0);
            if (iid) mr_grant_item(rt, seat, iid);
        }
    } else if (strcmp(k, "SERVER_POOL_CHAR") == 0) {
        int32_t cnt = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
        const char *pid = mr_bb_str(g->bb_str, g->bb_str_count, "pool", "");
        int32_t pi = sh_rules_find_pool(rt->catalog, pid);
        if (pi >= 0 && rt->catalog->sp.pools[pi].item_count > 0) {
            const ShSpPoolDef *pld = &rt->catalog->sp.pools[pi];
            for (int32_t i = 0; i < cnt; i++) {
                int32_t pick = sh_rng_int(&rt->rng_meta, pld->item_count);
                int32_t midx = mr_match_chess_idx_for_id(rt, pld->items[pick]);
                if (midx >= 0) mr_grant_chess(rt, seat, midx, pld->golden);
            }
        }
    } else if (strcmp(k, "SERVER_MOST_BOND") == 0) {
        int32_t best[SH_RULES_MAX_BONDS], bc = 0, top = 0;
        for (int32_t b = 0; b < rt->catalog->bond_count; b++) {
            if (g->event_type == SH_GAR_EV_SERVER_CHESS_SOLD && rt->catalog->bonds[b].count_mode == SH_BOND_MODE_BOARD_ALL_ELITE) continue;
            int32_t c = st->bond_counts[b];
            if (c > top) { top = c; best[0] = b; bc = 1; }
            else if (c == top && c > 0) best[bc++] = b;
        }
        if (bc > 1) sh_rng_shuffle_i32(&rt->rng_meta, best, bc);
        int32_t excl = (strstr(g->desc, "自身除外") || strstr(g->desc, "无法获得自身")) && self ? self->chess_idx : -1;
        for (int32_t i = 0; i < bc; i++) {
            int32_t cid = mr_roll_chess_filtered(rt, pl->level > 0 ? pl->level : 1, 0, rt->catalog->bonds[best[i]].bond_id, excl);
            if (cid >= 0 && mr_grant_chess(rt, seat, cid, false)) break;
        }
    } else if (strcmp(k, "SERVER_ONCE_GOLD") == 0) {
        st->pending_funds += (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
    } else if (strcmp(k, "SERVER_ONCE_GOLD_WITH_BOND_CONDITION") == 0) {
        bool ok = (where != 1);
        if (!ok) {
            char blist[8][64];
            int32_t bn = mr_split_csv(mr_bb_str(g->bb_str, g->bb_str_count, "bond", ""), blist, 8);
            for (int32_t i = 0; i < bn; i++) {
                int32_t bi = sh_rules_find_bond(rt->catalog, blist[i]);
                if (bi >= 0 && (st->bond_active_mask & (UINT32_C(1) << (unsigned)bi))) ok = true;
            }
        }
        if (ok) st->pending_funds += (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
    } else if (strcmp(k, "SERVER_SELL_CHESS_GAIN_SPECIAL_GOODS") == 0) {
        char pk[16];
        snprintf(pk, sizeof(pk), "pool%d", pl->level > 0 ? pl->level : 1);
        const char *pid = mr_bb_str(g->bb_str, g->bb_str_count, pk, mr_bb_str(g->bb_str, g->bb_str_count, "max_pool", ""));
        int32_t pi = sh_rules_find_pool(rt->catalog, pid);
        int32_t exact_t = pi >= 0 ? rt->catalog->sp.pools[pi].tier : 1;
        const char *id_strs[3];
        char tmp[3][SH_RULES_ID_MAX];
        int32_t ic = 0;
        for (int32_t i = 0; i < 3; i++) {
            int32_t cid = mr_roll_chess_filtered(rt, 6, exact_t, NULL, -1);
            if (cid >= 0) {
                const ShChessRuleDef *cr = mr_chess_of_match_idx(rt, cid);
                if (cr) mr_copy_cstr(tmp[ic], SH_RULES_ID_MAX, cr->chess_id);
                else snprintf(tmp[ic], SH_RULES_ID_MAX, "chess_%d", cid);
                id_strs[ic] = tmp[ic];
                ic++;
            }
        }
        if (ic > 0) mr_push_offer(rt, seat, 1, "garrison", id_strs, ic, 1, exact_t);
    } else if (strcmp(k, "SERVER_TRIGGER_ANOTHER") == 0 && self) {
        ShGarrisonEvent ev_t = mr_parse_garrison_event(mr_bb_str(g->bb_str, g->bb_str_count, "event", "SERVER_GAIN"));
        if (strcmp(mr_bb_str(g->bb_str, g->bb_str_count, "scope", ""), "front") == 0) {
            ShMatchUnit *f = mr_front_or_behind(pl, self, 1);
            if (f && f->uid != self->uid) sh_garrison_trigger_piece(rt, seat, f->uid, ev_t, 0);
        } else {
            /* farright: highest row, then highest col */
            ShMatchUnit *best_u = NULL;
            for (int32_t u = 0; u < SH_MATCH_BOARD_SLOTS; u++) {
                ShMatchUnit *p = &pl->board[u];
                if (!p->active || p->kind != SH_PIECE_CHESS || p->uid == self->uid) continue;
                if (!best_u || p->r > best_u->r || (p->r == best_u->r && p->c > best_u->c)) best_u = p;
            }
            if (best_u) sh_garrison_trigger_piece(rt, seat, best_u->uid, ev_t, 0);
        }
    } else if (strcmp(k, "SERVER_TRIGGER_FRONT_COUNT") == 0 && self && where == 0) {
        int32_t cnt = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 2);
        ShGarrisonEvent ev_t = mr_parse_garrison_event(mr_bb_str(g->bb_str, g->bb_str_count, "event", "SERVER_GAIN"));
        for (int32_t step = 1; step <= cnt && step <= 8; step++) {
            ShMatchUnit *f = mr_front_or_behind(pl, self, step);
            if (f && f->uid != self->uid) sh_garrison_trigger_piece(rt, seat, f->uid, ev_t, 0);
        }
    } else if ((strcmp(k, "SERVER_FRONT_SAME_EFFECT_PREP_FIN") == 0 ||
                strcmp(k, "SERVER_FRONT_SAME_EFFECT_PREP_START") == 0) && self && where == 0) {
        ShGarrisonEvent ev_t = strcmp(k, "SERVER_FRONT_SAME_EFFECT_PREP_FIN") == 0
            ? SH_GAR_EV_SERVER_PREP_FIN : SH_GAR_EV_SERVER_PREP_START;
        ShMatchUnit *target = mr_front_or_behind(pl, self, 1);
        for (int32_t hop = 0; hop < 8 && target; hop++) {
            const ShChessRuleDef *tc = mr_chess_of_match_idx(rt, target->chess_idx);
            if (!tc) { target = NULL; break; }
            bool same_copier = false;
            bool has_any = false;
            for (int32_t gi = 0; gi < tc->garrison_count; gi++) {
                int32_t idx = sh_rules_find_garrison(rt->catalog, tc->garrison_ids[gi]);
                if (idx >= 0 && rt->catalog->garrisons[idx].event_type == ev_t) {
                    has_any = true;
                    if (strcmp(rt->catalog->garrisons[idx].effect_key, k) == 0) same_copier = true;
                }
            }
            if (!has_any) { target = NULL; break; }
            if (!same_copier) break;
            target = mr_front_or_behind(pl, target, 1);
        }
        if (target && target->uid != self->uid) sh_garrison_trigger_piece(rt, seat, target->uid, ev_t, self->uid);
    } else if (strcmp(k, "SERVER_SELF_SELL_PRICE_DELTA") == 0 && self && where == 0) {
        ShPieceMetaState *pm = mr_piece_meta_get(st, self->uid, true);
        if (pm) {
            int32_t cur = pm->sell_price_override >= 0 ? pm->sell_price_override : 1;
            int32_t add = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
            pm->sell_bonus += add;
            pm->sell_price_override = cur + add;
        }
    } else if (strcmp(k, "SERVER_SELF_SELL_PRICE_FIXED") == 0 && self) {
        ShPieceMetaState *pm = mr_piece_meta_get(st, self->uid, true);
        if (pm) {
            pm->sell_price_override = (int32_t)mr_bb_num(g->bb, g->bb_count, "price", 1);
            pm->sell_bonus = 0;
            pm->sell_fixed = true;
        }
    } else if (strcmp(k, "SERVER_GAIN_RANDOM_EQUIP") == 0) {
        int32_t cnt = mr_bb_has_num(g->bb, g->bb_count, "count") ? (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1) : 1;
        for (int32_t i = 0; i < cnt; i++) {
            const char *iid = mr_roll_item_by_tier(rt, 1, pl->level, NULL, 0);
            if (iid) mr_grant_item(rt, seat, iid);
        }
    } else if (strcmp(k, "SERVER_GAIN_SPECIAL_REFRESH_BOND_CHAR") == 0) {
        const char *bond = mr_bb_str(g->bb_str, g->bb_str_count, "bond", "");
        int32_t cnt = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 1);
        if (*bond && cnt > 0 && st->bond_refresh_count < SH_RULES_MAX_BOND_REFRESH) {
            mr_copy_cstr(st->bond_refreshes[st->bond_refresh_count].bond_id, 32, bond);
            st->bond_refreshes[st->bond_refresh_count].count = cnt;
            st->bond_refresh_count++;
        }
    } else if (strcmp(k, "SERVER_CONVERT_TEMP_BOND") == 0) {
        int32_t bi = sh_rules_find_bond(rt->catalog, mr_bb_str(g->bb_str, g->bb_str_count, "bond", ""));
        int32_t want = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 0);
        if (bi >= 0 && want > 0 && st->temp_layers[bi] > 0) {
            int32_t take = st->temp_layers[bi] < want ? st->temp_layers[bi] : want;
            st->temp_layers[bi] -= take;
            sh_rules_add_layers(rt, seat, rt->catalog->bonds[bi].bond_id, take, false);
        }
    } else if (strcmp(k, "SERVER_ADD_ACTIVATED_BOND_BY_ALIVE_CHAR") == 0 && ev) {
        int32_t living = ev->alive_ops_end;
        if (mr_bb_has_num(g->bb, g->bb_count, "max_count")) {
            int32_t mc = (int32_t)mr_bb_num(g->bb, g->bb_count, "max_count", 0);
            if (living > mc) living = mc;
        }
        int32_t n = living * (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 0);
        if (n > 0) {
            const char *bs = mr_bb_str(g->bb_str, g->bb_str_count, "bond", "");
            if (strcmp(bs, "SELF") == 0 && self) {
                int32_t pb[8];
                int32_t bn = mr_piece_bonds(rt, seat, self, pb, 8);
                for (int32_t i = 0; i < bn; i++) sh_rules_add_layers(rt, seat, rt->catalog->bonds[pb[i]].bond_id, n, true);
            } else {
                char blist[8][64];
                int32_t bn = mr_split_csv(bs, blist, 8);
                for (int32_t i = 0; i < bn; i++) sh_rules_add_layers(rt, seat, blist[i], n, true);
            }
        }
    } else if (strcmp(k, "SERVER_ADD_BOND_BOARD_EQUIP_CHAR") == 0) {
        int32_t n = (int32_t)mr_bb_num(g->bb, g->bb_count, "count", 0);
        char blist[8][64];
        int32_t bn = mr_split_csv(mr_bb_str(g->bb_str, g->bb_str_count, "bond", ""), blist, 8);
        for (int32_t u = 0; u < SH_MATCH_BOARD_SLOTS; u++) {
            if (pl->board[u].active && pl->board[u].kind == SH_PIECE_CHESS && pl->board[u].item_count > 0) {
                for (int32_t i = 0; i < bn; i++) sh_rules_add_layers(rt, seat, blist[i], n, g->require_active);
            }
        }
    }
    rt->garrison_triggers++;
}

SH_API int32_t sh_garrison_trigger_piece(ShMatchRulesRuntime *rt, int32_t seat,
                                         uint32_t piece_uid, ShGarrisonEvent event_type,
                                         uint32_t as_piece_uid) {
    if (!mr_valid_seat(rt, seat) || event_type == SH_GAR_EV_SERVER_PRICE || event_type == SH_GAR_EV_IN_BATTLE) return 0;
    if (rt->dispatch_depth >= SH_RULES_MAX_DISPATCH_DEPTH) return 0;
    ShMatchPlayer *pl = &rt->match->players[seat];
    int32_t where = 0;
    ShMatchUnit *piece = mr_find_unit_loc(pl, piece_uid, &where, NULL);
    if (!piece || piece->kind != SH_PIECE_CHESS) return 0;
    ShMatchUnit *self = as_piece_uid ? mr_find_unit_loc(pl, as_piece_uid, &where, NULL) : piece;
    if (!self) self = piece;
    const ShChessRuleDef *cr = mr_chess_of_match_idx(rt, piece->chess_idx);
    if (!cr) return 0;

    int32_t ran = 0;
    rt->dispatch_depth++;
    int32_t repeat = (event_type == SH_GAR_EV_SERVER_GAIN) ? sh_garrison_invest_repeat(rt, seat) : 1;
    ShRuleEvent ev = { .round = rt->match->round, .trigger = true, .piece_uid = self->uid, .def_idx = self->chess_idx };
    for (int32_t i = 0; i < cr->garrison_count; i++) {
        int32_t gi = sh_rules_find_garrison(rt->catalog, cr->garrison_ids[i]);
        if (gi < 0 || rt->catalog->garrisons[gi].event_type != event_type) continue;
        for (int32_t r = 0; r < repeat; r++) {
            mr_exec_garrison(rt, seat, &rt->catalog->garrisons[gi], self, where, &ev);
        }
        ran++;
    }
    rt->dispatch_depth--;
    return ran;
}

static ShGarrisonEvent mr_hook_to_garrison_event(ShRuleHook hook) {
    switch (hook) {
        case SH_RHOOK_GAIN:          return SH_GAR_EV_SERVER_GAIN;
        case SH_RHOOK_PREP_START:    return SH_GAR_EV_SERVER_PREP_START;
        case SH_RHOOK_PREP_END:      return SH_GAR_EV_SERVER_PREP_FIN;
        case SH_RHOOK_SOLD:          return SH_GAR_EV_SERVER_CHESS_SOLD;
        case SH_RHOOK_PRICE:         return SH_GAR_EV_SERVER_PRICE;
        case SH_RHOOK_REFRESH:       return SH_GAR_EV_SERVER_REFRESH;
        case SH_RHOOK_BATTLE_RESULT: return SH_GAR_EV_SERVER_BATTLE_FIN;
        default:                     return SH_GAR_EV_IN_BATTLE;
    }
}

static void mr_dispatch_garrisons(ShMatchRulesRuntime *rt, int32_t seat, ShRuleHook hook, ShRuleEvent *ev) {
    ShGarrisonEvent ev_t = mr_hook_to_garrison_event(hook);
    if (ev_t == SH_GAR_EV_IN_BATTLE) return;
    ShMatchPlayer *pl = &rt->match->players[seat];

    if (hook == SH_RHOOK_PRICE && ev && ev->kind == SH_PIECE_CHESS) {
        const ShChessRuleDef *cr = mr_chess_of_match_idx(rt, ev->def_idx);
        if (!cr) return;
        for (int32_t i = 0; i < cr->garrison_count; i++) {
            int32_t gi = sh_rules_find_garrison(rt->catalog, cr->garrison_ids[i]);
            if (gi >= 0 && rt->catalog->garrisons[gi].event_type == SH_GAR_EV_SERVER_PRICE) {
                mr_exec_garrison(rt, seat, &rt->catalog->garrisons[gi], NULL, 3, ev);
            }
        }
        return;
    }
    if ((hook == SH_RHOOK_GAIN || hook == SH_RHOOK_SOLD) && ev && ev->kind == SH_PIECE_CHESS) {
        ShMatchUnit *u = mr_find_unit_loc(pl, ev->piece_uid, NULL, NULL);
        const ShChessRuleDef *cr = mr_chess_of_match_idx(rt, ev->def_idx);
        if (!cr) return;
        int32_t rep = (hook == SH_RHOOK_GAIN) ? sh_garrison_invest_repeat(rt, seat) : 1;
        for (int32_t i = 0; i < cr->garrison_count; i++) {
            int32_t gi = sh_rules_find_garrison(rt->catalog, cr->garrison_ids[i]);
            if (gi >= 0 && rt->catalog->garrisons[gi].event_type == ev_t) {
                for (int32_t r = 0; r < rep; r++) mr_exec_garrison(rt, seat, &rt->catalog->garrisons[gi], u, 1, ev);
            }
        }
        return;
    }
    /* Board pieces, then hand pieces */
    for (int32_t u = 0; u < SH_MATCH_BOARD_SLOTS; u++) {
        if (!pl->board[u].active || pl->board[u].kind != SH_PIECE_CHESS) continue;
        const ShChessRuleDef *cr = mr_chess_of_match_idx(rt, pl->board[u].chess_idx);
        if (!cr) continue;
        for (int32_t i = 0; i < cr->garrison_count; i++) {
            int32_t gi = sh_rules_find_garrison(rt->catalog, cr->garrison_ids[i]);
            if (gi >= 0 && rt->catalog->garrisons[gi].event_type == ev_t) {
                mr_exec_garrison(rt, seat, &rt->catalog->garrisons[gi], &pl->board[u], 0, ev);
            }
        }
    }
    for (int32_t u = 0; u < SH_MATCH_HAND_SLOTS; u++) {
        if (!pl->hand[u].active || pl->hand[u].kind != SH_PIECE_CHESS) continue;
        const ShChessRuleDef *cr = mr_chess_of_match_idx(rt, pl->hand[u].chess_idx);
        if (!cr) continue;
        for (int32_t i = 0; i < cr->garrison_count; i++) {
            int32_t gi = sh_rules_find_garrison(rt->catalog, cr->garrison_ids[i]);
            if (gi >= 0 && rt->catalog->garrisons[gi].event_type == ev_t && !rt->catalog->garrisons[gi].in_board_only) {
                mr_exec_garrison(rt, seat, &rt->catalog->garrisons[gi], &pl->hand[u], 1, ev);
            }
        }
    }
}

/* Add-on Bond Meta (助力 deputShip, 远见 visiShip, 奇迹 miraShip, 灵巧 skillfulShip) */
static void mr_settle_bond_coins(ShMatchRulesRuntime *rt, int32_t seat, const char *bond_id, const char *ckey) {
    int32_t bi = sh_rules_find_bond(rt->catalog, bond_id);
    if (bi < 0 || (rt->seats[seat].bond_active_mask & (UINT32_C(1) << (unsigned)bi)) == 0) return;
    const ShBondRuleDef *bd = &rt->catalog->bonds[bi];
    for (int32_t i = 0; i < bd->buff_count; i++) {
        if (strcmp(bd->buffs[i].key, "bond_layer_gain_coin") != 0) continue;
        int32_t step = (int32_t)mr_bb_num(bd->buffs[i].bb, bd->buffs[i].bb_count, "layer", 0);
        int32_t coin = (int32_t)mr_bb_num(bd->buffs[i].bb, bd->buffs[i].bb_count, "count", 0);
        if (step <= 0 || coin <= 0) continue;
        int32_t L = rt->seats[seat].layers[bi];
        if (L > SH_BOND_LAYER_CAP) L = SH_BOND_LAYER_CAP;
        int32_t due = L / step;
        int32_t paid = sh_rules_counter_get(rt, seat, ckey);
        if (due > paid) {
            sh_rules_counter_set(rt, seat, ckey, due);
            int32_t gain = (due - paid) * coin;
            if (rt->seats[seat].prep_ended_round == rt->match->round) rt->seats[seat].pending_funds += gain;
            else rt->match->players[seat].gold += gain;
        }
    }
}

static void mr_dispatch_addon_bonds(ShMatchRulesRuntime *rt, int32_t seat, ShRuleHook hook, ShRuleEvent *ev) {
    ShRulesSeatState *st = &rt->seats[seat];
    ShMatchPlayer *pl = &rt->match->players[seat];

    /* 助力 deputShip: onPrepEnd adds +layer (+more_layer at tier 2) to all active bonds */
    if (hook == SH_RHOOK_PREP_END) {
        st->prep_ended_round = rt->match->round;
        int32_t di = sh_rules_find_bond(rt->catalog, "deputShip");
        if (di >= 0 && (st->bond_active_mask & (UINT32_C(1) << (unsigned)di))) {
            const ShBondRuleDef *bd = &rt->catalog->bonds[di];
            int32_t add = 0;
            for (int32_t i = 0; i < bd->buff_count; i++) {
                if (strcmp(bd->buffs[i].key, "bond_activated_add_layer") == 0) {
                    int32_t l1 = (int32_t)mr_bb_num(bd->buffs[i].bb, bd->buffs[i].bb_count, "layer", 4);
                    int32_t l2 = (int32_t)mr_bb_num(bd->buffs[i].bb, bd->buffs[i].bb_count, "more_layer", l1);
                    add = st->bond_tiers[di] >= 2 ? l2 : l1;
                }
            }
            if (add > 0) {
                for (int32_t b = 0; b < rt->catalog->bond_count; b++) {
                    if (st->bond_active_mask & (UINT32_C(1) << (unsigned)b)) {
                        sh_rules_add_layers(rt, seat, rt->catalog->bonds[b].bond_id, add, true);
                    }
                }
            }
        }
    }

    /* 远见 visiShip & 奇迹 miraShip milestone coins & discount latch */
    if (hook == SH_RHOOK_LAYERS || hook == SH_RHOOK_ACTIVE_BONDS || hook == SH_RHOOK_ROUND_START ||
        hook == SH_RHOOK_PREP_START || hook == SH_RHOOK_PREP_END || hook == SH_RHOOK_GAIN) {
        mr_settle_bond_coins(rt, seat, "visiShip", "bondaddon:visi:paid");
        mr_settle_bond_coins(rt, seat, "miraShip", "bondaddon:mira:paid");

        int32_t vi = sh_rules_find_bond(rt->catalog, "visiShip");
        if (vi >= 0 && (st->bond_active_mask & (UINT32_C(1) << (unsigned)vi))) {
            int32_t L = st->layers[vi];
            int32_t cur = sh_rules_counter_get(rt, seat, "bondaddon:visi:disc");
            int32_t t = L >= 150 ? 2 : L >= 80 ? 1 : 0;
            if (t > cur) sh_rules_counter_set(rt, seat, "bondaddon:visi:disc", t);
        }
    }

    if (hook == SH_RHOOK_PRICE && ev && ev->kind == SH_PIECE_CHESS) {
        int32_t t = sh_rules_counter_get(rt, seat, "bondaddon:visi:disc");
        if (t >= 2 || (t == 1 && mr_chess_has_bond(rt, ev->def_idx, "visiShip"))) {
            ev->price = ev->price > 0 ? ev->price - 1 : 0;
        }
    }

    if (hook == SH_RHOOK_REFRESH && (!ev || !ev->trigger)) {
        int32_t mi = sh_rules_find_bond(rt->catalog, "miraShip");
        if (mi >= 0 && (st->bond_active_mask & (UINT32_C(1) << (unsigned)mi)) && pl->free_refreshes == 0) {
            const ShBondRuleDef *bd = &rt->catalog->bonds[mi];
            double basep = 0.10, per_l = 0.005;
            for (int32_t i = 0; i < bd->buff_count; i++) {
                if (strcmp(bd->buffs[i].key, "bond_refresh_shop_next_free") == 0) {
                    basep = mr_bb_num(bd->buffs[i].bb, bd->buffs[i].bb_count, "baseprob", 0.10);
                    per_l = mr_bb_num(bd->buffs[i].bb, bd->buffs[i].bb_count, "prob", 0.005);
                }
            }
            double prob = basep + per_l * (double)st->layers[mi];
            if (prob > 1.0) prob = 1.0;
            if (sh_rng_chance(&rt->rng_meta, prob)) pl->free_refreshes++;
        }
    }
}

static void mr_dispatch_effects(ShMatchRulesRuntime *rt, int32_t seat, ShRuleHook hook, ShRuleEvent *ev) {
    ShRulesSeatState *st = &rt->seats[seat];
    ShMatchPlayer *pl = &rt->match->players[seat];

    for (int32_t i = 0; i < st->effect_count; ) {
        ShRuleEffectRef *er = &st->effects[i];
        bool removed = false;
        if (hook == SH_RHOOK_ROUND_START && strcmp(er->key, "effect:builtin_round_coin") == 0) {
            if (er->param_int > 0) pl->gold += er->param_int;
        } else if (hook == SH_RHOOK_ROUND_START && strcmp(er->key, "effect:builtin_gift") == 0) {
            int32_t to = er->target_seat;
            if (mr_valid_seat(rt, to) && !rt->match->players[to].eliminated) {
                int32_t cid = er->param_int & 0xFFFF;
                bool gold = (er->param_int & 0x10000) != 0;
                if (mr_grant_chess(rt, to, cid, gold)) {
                    mr_remove_effect_idx(st, i);
                    removed = true;
                }
            } else {
                mr_remove_effect_idx(st, i);
                removed = true;
            }
        } else if (hook == SH_RHOOK_BUY && ev && ev->kind == SH_PIECE_ITEM &&
                   strcmp(er->key, "effect:builtin_next_buy_golden_item") == 0) {
            ShMatchUnit *u = mr_find_unit_loc(pl, ev->piece_uid, NULL, NULL);
            if (u && u->star < 2) {
                u->star = 2;
                er->counter--;
                if (er->counter <= 0) { mr_remove_effect_idx(st, i); removed = true; }
            }
        } else if (hook == SH_RHOOK_BUY && ev && ev->kind == SH_PIECE_CHESS &&
                   strcmp(er->key, "effect:builtin_next_buy_elite") == 0) {
            ShMatchUnit *u = mr_find_unit_loc(pl, ev->piece_uid, NULL, NULL);
            if (u && u->star < 2) {
                u->star = 2;
                er->counter--;
                if (er->counter <= 0) { mr_remove_effect_idx(st, i); removed = true; }
            }
        }
        if (!removed) i++;
    }
}

SH_API void sh_match_rules_dispatch(ShMatchRulesRuntime *rt, int32_t seat, ShRuleHook hook, ShRuleEvent *ev) {
    if (!mr_valid_seat(rt, seat) || rt->dispatch_depth >= SH_RULES_MAX_DISPATCH_DEPTH) return;
    ShMatchPlayer *pl = &rt->match->players[seat];
    if (pl->eliminated) return;
    ShRulesSeatState *st = &rt->seats[seat];

    rt->dispatch_depth++;

    /* Bookkeeping on key hooks */
    if (hook == SH_RHOOK_ROUND_START) {
        st->round_spent = 0;
        st->round_refreshes = 0;
        st->round_gained_chess = 0;
        st->round_sold_chess = 0;
        if (st->pending_funds > 0) {
            pl->gold += st->pending_funds;
            st->pending_funds = 0;
        }
        /* Passbook growth for held 定期存折 */
        for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
            if (pl->hand[i].active && pl->hand[i].kind == SH_PIECE_ITEM) {
                const ShItemRuleDef *it = mr_item_of_match_idx(rt, pl->hand[i].chess_idx);
                if (it) {
                    for (int32_t b = 0; b < it->buff_count; b++) {
                        if (strcmp(it->buffs[b].key, "equip_destory_gain_coin") == 0) {
                            char pk[64];
                            snprintf(pk, sizeof(pk), "passbook:%u", pl->hand[i].uid);
                            int32_t step = (int32_t)mr_bb_num(it->buffs[b].bb, it->buffs[b].bb_count, "delta", 1);
                            sh_rules_counter_inc(rt, seat, pk, step);
                        }
                    }
                }
            }
        }
    } else if (hook == SH_RHOOK_REFRESH) {
        st->round_refreshes++;
    } else if (hook == SH_RHOOK_SPEND && ev) {
        st->round_spent += ev->amount;
        st->total_gold_spent += ev->amount;
    } else if (hook == SH_RHOOK_SOLD && ev && ev->kind == SH_PIECE_CHESS) {
        st->round_sold_chess++;
    }

    /* 0. onPrice runs priced chess's own garrisons FIRST */
    if (hook == SH_RHOOK_PRICE) {
        mr_dispatch_garrisons(rt, seat, hook, ev);
    }

    /* 1. Band (active command buffs OR band buffs) */
    if (st->band_id[0]) {
        int32_t bi = sh_rules_find_band(rt->catalog, st->band_id);
        if (bi >= 0) {
            mr_dispatch_band_buffs(rt, seat, st->band_id, rt->catalog->bands[bi].buffs,
                                   rt->catalog->bands[bi].buff_count, hook, ev);
        }
        /* Command discounts on item price / buy and prepEnd mark healing */
        if (hook == SH_RHOOK_PRICE && ev && ev->kind == SH_PIECE_ITEM) {
            int32_t disc = 0;
            for (int32_t i = 0; i < st->discount_count; i++) {
                if (st->discounts[i].remaining > 0) disc += st->discounts[i].amount;
            }
            ev->price = ev->price > disc ? ev->price - disc : 0;
        } else if (hook == SH_RHOOK_BUY && ev && ev->kind == SH_PIECE_ITEM) {
            for (int32_t i = 0; i < st->discount_count; i++) {
                if (st->discounts[i].remaining > 0) st->discounts[i].remaining--;
            }
        } else if (hook == SH_RHOOK_PREP_END) {
            for (int32_t i = 0; i < st->mark_count; i++) {
                ShCommandMark *m = &st->marks[i];
                if (m->round != rt->match->round || m->prep_applied) continue;
                if (m->heal_amount > 0 && mr_valid_seat(rt, m->heal_seat) && !rt->match->players[m->heal_seat].eliminated) {
                    rt->match->players[m->heal_seat].hp += m->heal_amount;
                }
                m->prep_applied = true;
            }
        }
    }

    /* 2. Add-on Bonds */
    mr_dispatch_addon_bonds(rt, seat, hook, ev);

    /* 3. Garrisons (non-price) */
    if (hook != SH_RHOOK_PRICE) {
        mr_dispatch_garrisons(rt, seat, hook, ev);
    }

    /* 4. Equipped items */
    mr_dispatch_equipped_items(rt, seat, hook, ev);

    /* 5. Persistent effects */
    mr_dispatch_effects(rt, seat, hook, ev);

    rt->dispatch_depth--;
}

SH_API void sh_match_rules_dispatch_eliminated(ShMatchRulesRuntime *rt, int32_t seat, ShRuleHook hook) {
    if (!mr_valid_seat(rt, seat) || hook != SH_RHOOK_ROUND_START) return;
    if (!rt->match->players[seat].eliminated) return;
    ShRulesSeatState *st = &rt->seats[seat];
    for (int32_t i = 0; i < st->effect_count; ) {
        ShRuleEffectRef *er = &st->effects[i];
        bool removed = false;
        if (er->after_elimination && strcmp(er->key, "effect:builtin_gift") == 0) {
            int32_t to = er->target_seat;
            if (mr_valid_seat(rt, to) && !rt->match->players[to].eliminated) {
                int32_t cid = er->param_int & 0xFFFF;
                bool gold = (er->param_int & 0x10000) != 0;
                if (mr_grant_chess(rt, to, cid, gold)) {
                    mr_remove_effect_idx(st, i);
                    removed = true;
                }
            }
        }
        if (!removed) i++;
    }
}

/* =========================================================================
 * Section 5: 联防 (ShUniteField), 最终攻势 / 隐藏 Boss & HMAC Match Secret
 * ========================================================================= */

SH_API ShUniteHelperMetrics sh_unite_helper_metrics(const ShMatchRulesRuntime *rt, int32_t seat,
                                                    const ShUniteNormalResult *res) {
    ShUniteHelperMetrics m;
    memset(&m, 0, sizeof(m));
    m.seat = seat;
    if (!mr_valid_seat(rt, seat)) return m;
    const ShMatchPlayer *pl = &rt->match->players[seat];
    const ShRulesSeatState *st = &rt->seats[seat];
    m.bot_controlled = (pl->is_bot != 0);

    uint32_t op_uids[SH_MATCH_BOARD_SLOTS];
    int32_t op_cnt = 0;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (pl->board[i].active && pl->board[i].kind == SH_PIECE_CHESS) {
            op_uids[op_cnt++] = pl->board[i].uid;
        }
    }
    m.units = op_cnt;
    m.standing = op_cnt;

    for (int32_t b = 0; b < rt->catalog->bond_count && b < SH_RULES_MAX_BONDS; b++) {
        if ((st->bond_active_mask & (UINT32_C(1) << (unsigned)b)) == 0) continue;
        m.active = true;
        m.active_bonds++;
        if (rt->catalog->regulation_layers && rt->catalog->bonds[b].no_stack) continue;
        int32_t stored = st->layers[b];
        int32_t pending = (res && res->pending_layer_gains[b] > 0) ? res->pending_layer_gains[b] : 0;
        int32_t add = mr_layer_gain_room(stored, pending, rt->layer_cap_off);
        m.layers += stored + add;
    }

    if (res && res->units_end_count > 0) {
        int32_t standing = 0;
        for (int32_t i = 0; i < res->units_end_count; i++) {
            if (!res->units_end[i].alive) continue;
            for (int32_t k = 0; k < op_cnt; k++) {
                if (op_uids[k] == res->units_end[i].uid) { standing++; break; }
            }
        }
        m.standing = standing;
    }
    return m;
}

static int mr_cmp_unite_select(const ShUniteHelperMetrics *a, const ShUniteHelperMetrics *b, bool humans_first) {
    if (humans_first && a->bot_controlled != b->bot_controlled) return a->bot_controlled ? 1 : -1;
    if (a->units != b->units) return b->units - a->units;
    if (a->active != b->active) return b->active ? 1 : -1;
    if (a->standing != b->standing) return b->standing - a->standing;
    if (a->active_bonds != b->active_bonds) return b->active_bonds - a->active_bonds;
    if (a->layers != b->layers) return b->layers - a->layers;
    return a->seat - b->seat;
}

static int mr_cmp_unite_pair(const ShUniteHelperMetrics *a, const ShUniteHelperMetrics *b, bool humans_first) {
    if (humans_first && a->bot_controlled != b->bot_controlled) return a->bot_controlled ? 1 : -1;
    if (a->units != b->units) return b->units - a->units;
    if (a->active != b->active) return b->active ? 1 : -1;
    if (a->layers != b->layers) return b->layers - a->layers;
    if (a->standing != b->standing) return b->standing - a->standing;
    if (a->active_bonds != b->active_bonds) return b->active_bonds - a->active_bonds;
    return a->seat - b->seat;
}

static void mr_sort_helpers(ShUniteHelperMetrics *arr, int32_t n, bool humans_first, bool pair_mode) {
    for (int32_t i = 0; i < n; i++) {
        for (int32_t j = i + 1; j < n; j++) {
            int c = pair_mode ? mr_cmp_unite_pair(&arr[i], &arr[j], humans_first)
                              : mr_cmp_unite_select(&arr[i], &arr[j], humans_first);
            if (c > 0) {
                ShUniteHelperMetrics tmp = arr[i];
                arr[i] = arr[j];
                arr[j] = tmp;
            }
        }
    }
}

SH_API bool sh_unite_plan(const ShMatchRulesRuntime *rt,
                          const ShUniteNormalResult *results, int32_t result_count,
                          ShUnitePlan *out_plan) {
    if (!rt || !results || result_count <= 0 || !out_plan) return false;
    memset(out_plan, 0, sizeof(*out_plan));
    if (rt->is_solo) return false;

    ShUniteHelperMetrics perfects[SH_MAX_PLAYER_CAPACITY];
    int32_t perf_cnt = 0;
    int32_t alive_cnt = 0;
    for (int32_t i = 0; i < rt->match->num_players; i++) {
        if (!rt->match->players[i].eliminated) alive_cnt++;
    }

    for (int32_t i = 0; i < result_count; i++) {
        int32_t seat = results[i].seat;
        if (!mr_valid_seat(rt, seat) || rt->match->players[seat].eliminated) continue;
        int32_t counted = 0;
        for (int32_t k = 0; k < results[i].leaked_count; k++) {
            if (results[i].leaked[k].counted) counted++;
        }
        if (counted > 0) {
            out_plan->leaker_seats[out_plan->leaker_count++] = seat;
            for (int32_t k = 0; k < results[i].leaked_count; k++) {
                const ShUniteLeakRecord *lr = &results[i].leaked[k];
                if (!lr->counted) continue;
                if (!mr_has_enemy(rt->catalog, lr->enemy_key)) {
                    out_plan->not_reentered[seat]++;
                    continue;
                }
                if (out_plan->leaked_count < SH_UNITE_MAX_LEAKS) {
                    ShUniteLeakRecord dst = *lr;
                    dst.source_seat = seat;
                    dst.unite_runtime = false;
                    out_plan->leaked[out_plan->leaked_count++] = dst;
                }
            }
        } else if (results[i].perfect) {
            perfects[perf_cnt++] = sh_unite_helper_metrics(rt, seat, &results[i]);
        }
    }

    if (out_plan->leaker_count == 0 || perf_cnt == 0) return false;

    /* Select top 2 by selection order, then order the pair for right (colOffset=8) vs left (colOffset=0) */
    mr_sort_helpers(perfects, perf_cnt, rt->unite_humans_first, false);
    int32_t take = perf_cnt < SH_UNITE_MAX_HELPERS ? perf_cnt : SH_UNITE_MAX_HELPERS;
    ShUniteHelperMetrics chosen[SH_UNITE_MAX_HELPERS];
    for (int32_t i = 0; i < take; i++) chosen[i] = perfects[i];
    mr_sort_helpers(chosen, take, rt->unite_humans_first, true);

    out_plan->valid = true;
    out_plan->unite_round = 1;
    out_plan->helper_count = take;
    for (int32_t i = 0; i < take; i++) out_plan->helper_seats[i] = chosen[i].seat;

    /* Expanded capacity relay candidates (when >= 8 alive) */
    if (rt->capacity_experiment && alive_cnt >= 8) {
        for (int32_t i = take; i < perf_cnt; i++) {
            bool is_synth = false;
            for (int32_t r = 0; r < result_count; r++) {
                if (results[r].seat == perfects[i].seat) { is_synth = results[r].synthetic; break; }
            }
            if (!is_synth && out_plan->relay_candidate_count < SH_MAX_PLAYER_CAPACITY) {
                out_plan->relay_candidates[out_plan->relay_candidate_count++] = perfects[i].seat;
            }
        }
    }
    return true;
}

SH_API bool sh_unite_compose_field(const ShMatchRulesRuntime *rt,
                                   const ShUnitePlan *plan,
                                   const ShUniteNormalResult *results, int32_t result_count,
                                   double time_limit_sec,
                                   ShUniteField *out_field) {
    if (!rt || !plan || !plan->valid || !out_field) return false;
    memset(out_field, 0, sizeof(*out_field));
    out_field->active = true;
    out_field->helper_count = plan->helper_count;
    out_field->layer_gains_enabled = false; /* PRTS: unite never stacks IN_BATTLE layers */
    out_field->time_limit_sec = time_limit_sec > 0.0 ? time_limit_sec : 60.0;
    mr_copy_cstr(out_field->wave_template_id, sizeof(out_field->wave_template_id),
                 plan->helper_count > 1 ? "act1autochess_escaped_multi" : "act1autochess_escaped_single");

    for (int32_t h = 0; h < plan->helper_count && h < SH_UNITE_MAX_HELPERS; h++) {
        int32_t seat = plan->helper_seats[h];
        if (!mr_valid_seat(rt, seat)) continue;
        /* With 2 helpers, helper[0] stands on RIGHT half (colOffset = +8), helper[1] on LEFT (0).
         * With 1 helper, helper[0] keeps LEFT (0). */
        int32_t col_off = (plan->helper_count > 1 && h == 0) ? SH_UNITE_COL_OFFSET : 0;
        out_field->helper_seats[h] = seat;
        out_field->helper_col_offset[h] = col_off;

        const ShUniteNormalResult *nr = NULL;
        for (int32_t r = 0; r < result_count; r++) {
            if (results && results[r].seat == seat) { nr = &results[r]; break; }
        }

        /* Reached bond layers (persistent + capped pending from normal combat) */
        const ShRulesSeatState *st = &rt->seats[seat];
        out_field->helper_active_bond_mask[h] = st->bond_active_mask;
        for (int32_t b = 0; b < rt->catalog->bond_count && b < SH_RULES_MAX_BONDS; b++) {
            int32_t stored = st->layers[b];
            int32_t pend = (nr && nr->pending_layer_gains[b] > 0) ? nr->pending_layer_gains[b] : 0;
            int32_t add = mr_layer_gain_room(stored, pend, rt->layer_cap_off);
            out_field->helper_layers[h][b] = stored + add;
        }

        /* Board units with exact carryState & colOffset */
        const ShMatchPlayer *pl = &rt->match->players[seat];
        for (int32_t u = 0; u < SH_MATCH_BOARD_SLOTS && out_field->unit_count < SH_UNITE_MAX_UNITS; u++) {
            const ShMatchUnit *mu = &pl->board[u];
            if (!mu->active || mu->kind != SH_PIECE_CHESS) continue;
            ShUniteFieldUnit *fu = &out_field->units[out_field->unit_count++];
            memset(fu, 0, sizeof(*fu));
            fu->uid = mu->uid;
            fu->owner_seat = seat;
            fu->chess_idx = mu->chess_idx;
            fu->star = mu->star;
            fu->dir = mu->dir;
            fu->orig_r = mu->r;
            fu->orig_c = mu->c;
            fu->field_r = mu->r;
            fu->field_c = (int8_t)(mu->c + col_off);
            fu->item_count = mu->item_count;
            memcpy(fu->items, mu->items, sizeof(fu->items));
            fu->carry.down = false;
            fu->carry.hp_pct = 1.0;
            fu->carry.sp = 0.0;
            if (nr) {
                for (int32_t k = 0; k < nr->units_end_count; k++) {
                    if (nr->units_end[k].uid == mu->uid) {
                        const ShUniteUnitEndState *ue = &nr->units_end[k];
                        fu->carry.is_token = ue->is_token;
                        if (ue->is_token) {
                            fu->carry.sp = ue->alive && ue->sp > 0.0 ? ue->sp : 0.0;
                        } else if (!ue->alive) {
                            fu->carry.down = true;
                            fu->carry.hp_pct = 0.0;
                            fu->carry.sp = 0.0;
                        } else {
                            double hp = ue->hp_pct;
                            if (hp < 0.0) hp = 0.0;
                            if (hp > 1.0) hp = 1.0;
                            fu->carry.hp_pct = hp;
                            fu->carry.sp = ue->sp > 0.0 ? ue->sp : 0.0;
                        }
                        break;
                    }
                }
            }
        }
    }

    /* Copy shared escaped enemy wave spawns */
    out_field->spawn_count = plan->leaked_count < SH_UNITE_MAX_LEAKS ? plan->leaked_count : SH_UNITE_MAX_LEAKS;
    for (int32_t i = 0; i < out_field->spawn_count; i++) {
        out_field->spawns[i] = plan->leaked[i];
    }
    return true;
}

SH_API void sh_unite_account_survivors(const ShUnitePlan *plan,
                                       const ShUniteLeakRecord *unite_leaked, int32_t leaked_count,
                                       const ShUniteLeakRecord *unspawned, int32_t unspawned_count,
                                       const int32_t *killer_seats, int32_t killed_count,
                                       const int32_t *killed_bounty_coins,
                                       int32_t lp_cap,
                                       ShUniteSettlement *out_settle) {
    if (!plan || !out_settle) return;
    memset(out_settle, 0, sizeof(*out_settle));
    int32_t cap = lp_cap > 0 ? lp_cap : SH_UNITE_DEFAULT_LP_CAP;

    for (int32_t s = 0; s < SH_MAX_PLAYER_CAPACITY; s++) {
        out_settle->raw_survivors[s] = plan->not_reentered[s];
    }
    for (int32_t i = 0; i < leaked_count && unite_leaked; i++) {
        const ShUniteLeakRecord *l = &unite_leaked[i];
        if (!l->counted || l->unite_runtime) continue;
        if (l->source_seat >= 0 && l->source_seat < SH_MAX_PLAYER_CAPACITY) {
            out_settle->raw_survivors[l->source_seat]++;
        }
    }
    for (int32_t i = 0; i < unspawned_count && unspawned; i++) {
        const ShUniteLeakRecord *u = &unspawned[i];
        if (u->source_seat >= 0 && u->source_seat < SH_MAX_PLAYER_CAPACITY) {
            out_settle->raw_survivors[u->source_seat]++;
        }
    }
    for (int32_t i = 0; i < killed_count && killer_seats && killed_bounty_coins; i++) {
        int32_t ks = killer_seats[i];
        if (ks >= 0 && ks < SH_MAX_PLAYER_CAPACITY && killed_bounty_coins[i] > 0) {
            out_settle->bounty_gold[ks] += killed_bounty_coins[i];
        }
    }
    for (int32_t s = 0; s < SH_MAX_PLAYER_CAPACITY; s++) {
        int32_t raw = out_settle->raw_survivors[s];
        out_settle->total_survivors += raw;
        out_settle->lp_loss[s] = raw > cap ? cap : raw;
    }
    out_settle->all_stopped = (out_settle->total_survivors == 0);
}

SH_API bool sh_unite_plan_relay(const ShMatchRulesRuntime *rt,
                                const ShUnitePlan *prev_plan,
                                const ShUniteNormalResult *normal_results, int32_t normal_count,
                                const ShUniteLeakRecord *unite_leaked, int32_t leaked_count,
                                const ShUniteLeakRecord *unspawned, int32_t unspawned_count,
                                ShUnitePlan *out_relay) {
    if (!rt || !prev_plan || prev_plan->unite_round != 1 || prev_plan->relay_candidate_count == 0 || !out_relay) return false;
    memset(out_relay, 0, sizeof(*out_relay));

    ShUniteHelperMetrics cands[SH_MAX_PLAYER_CAPACITY];
    int32_t cc = 0;
    for (int32_t i = 0; i < prev_plan->relay_candidate_count; i++) {
        int32_t s = prev_plan->relay_candidates[i];
        if (!mr_valid_seat(rt, s) || rt->match->players[s].eliminated) continue;
        const ShUniteNormalResult *nr = NULL;
        for (int32_t r = 0; r < normal_count; r++) if (normal_results[r].seat == s) { nr = &normal_results[r]; break; }
        if (!nr || nr->synthetic || !nr->perfect) continue;
        cands[cc++] = sh_unite_helper_metrics(rt, s, nr);
    }
    if (cc == 0) return false;
    mr_sort_helpers(cands, cc, rt->unite_humans_first, false);
    int32_t take = cc < SH_UNITE_MAX_HELPERS ? cc : SH_UNITE_MAX_HELPERS;
    mr_sort_helpers(cands, take, rt->unite_humans_first, true);

    memcpy(out_relay->not_reentered, prev_plan->not_reentered, sizeof(out_relay->not_reentered));
    for (int32_t i = 0; i < leaked_count && unite_leaked; i++) {
        if (!unite_leaked[i].counted || unite_leaked[i].unite_runtime) continue;
        if (out_relay->leaked_count < SH_UNITE_MAX_LEAKS) out_relay->leaked[out_relay->leaked_count++] = unite_leaked[i];
    }
    for (int32_t i = 0; i < unspawned_count && unspawned; i++) {
        if (out_relay->leaked_count < SH_UNITE_MAX_LEAKS) out_relay->leaked[out_relay->leaked_count++] = unspawned[i];
    }
    if (out_relay->leaked_count == 0) return false;

    out_relay->valid = true;
    out_relay->unite_round = 2;
    out_relay->helper_count = take;
    for (int32_t i = 0; i < take; i++) out_relay->helper_seats[i] = cands[i].seat;
    out_relay->leaker_count = prev_plan->leaker_count;
    memcpy(out_relay->leaker_seats, prev_plan->leaker_seats, sizeof(out_relay->leaker_seats));
    return true;
}

/* --- Final Assault & Hidden Core --- */

SH_API ShBossPlacement sh_boss_field_placement(char side, int32_t row, int32_t col, uint8_t dir) {
    int32_t r = row >= 7 ? (row + SH_BOSS_ROW_OFFSET) : row;
    uint8_t d = dir <= SH_DIR_LEFT ? dir : SH_DIR_RIGHT;
    if (side == 'R' || side == 'r') {
        uint8_t md = (d == SH_DIR_RIGHT) ? SH_DIR_LEFT : (d == SH_DIR_LEFT ? SH_DIR_RIGHT : d);
        return (ShBossPlacement){ .row = r, .col = (SH_COLS - 1) - col, .dir = md };
    }
    return (ShBossPlacement){ .row = r, .col = col, .dir = d };
}

SH_API int32_t sh_boss_pair_players(const int32_t *alive_seats, int32_t alive_count,
                                    const ShBossPair *prev_pairs, int32_t prev_count,
                                    ShRng *rng, ShBossPair *out_pairs, int32_t max_pairs) {
    if (!alive_seats || alive_count <= 0 || !out_pairs || max_pairs <= 0) return 0;
    int32_t sorted[SH_MAX_PLAYER_CAPACITY];
    int32_t n = alive_count < SH_MAX_PLAYER_CAPACITY ? alive_count : SH_MAX_PLAYER_CAPACITY;
    for (int32_t i = 0; i < n; i++) sorted[i] = alive_seats[i];
    /* Sort ascending by seat */
    for (int32_t i = 0; i < n; i++) {
        for (int32_t j = i + 1; j < n; j++) {
            if (sorted[i] > sorted[j]) { int32_t t = sorted[i]; sorted[i] = sorted[j]; sorted[j] = t; }
        }
    }

    bool used[SH_MAX_PLAYER_CAPACITY] = {false};
    int32_t pc = 0;
    int32_t singles[SH_MAX_PLAYER_CAPACITY], sc = 0;

    if (prev_pairs && prev_count > 0) {
        for (int32_t p = 0; p < prev_count && pc < max_pairs; p++) {
            int32_t grp[2], gc = 0;
            for (int32_t k = 0; k < prev_pairs[p].count && k < 2; k++) {
                for (int32_t i = 0; i < n; i++) {
                    if (!used[i] && sorted[i] == prev_pairs[p].seats[k]) {
                        used[i] = true;
                        grp[gc++] = sorted[i];
                        break;
                    }
                }
            }
            if (gc == 2) {
                out_pairs[pc].seats[0] = grp[0];
                out_pairs[pc].seats[1] = grp[1];
                out_pairs[pc].count = 2;
                snprintf(out_pairs[pc].field_id, sizeof(out_pairs[pc].field_id), "b%d", pc + 1);
                pc++;
            } else if (gc == 1) {
                singles[sc++] = grp[0];
            }
        }
        for (int32_t i = 0; i < n; i++) if (!used[i]) singles[sc++] = sorted[i];
    } else {
        for (int32_t i = 0; i < n; i++) singles[sc++] = sorted[i];
        if (sc > 1 && rng) sh_rng_shuffle_i32(rng, singles, sc);
    }

    for (int32_t i = 0; i < sc && pc < max_pairs; i += 2) {
        out_pairs[pc].seats[0] = singles[i];
        if (i + 1 < sc) {
            out_pairs[pc].seats[1] = singles[i + 1];
            out_pairs[pc].count = 2;
        } else {
            out_pairs[pc].seats[1] = -1;
            out_pairs[pc].count = 1;
        }
        snprintf(out_pairs[pc].field_id, sizeof(out_pairs[pc].field_id), "b%d", pc + 1);
        pc++;
    }
    return pc;
}

SH_API double sh_boss_pool_hp(const ShMatchRulesCatalog *cat, const char *boss_id,
                              int32_t difficulty, bool is_solo, int32_t alive_count,
                              bool experimental, double hp_mul) {
    double base = 500000.0;
    if (cat && boss_id) {
        int32_t bi = sh_rules_find_boss(cat, boss_id);
        if (bi >= 0) {
            int32_t di = (difficulty >= 0 && difficulty < 4) ? difficulty : 1;
            if (cat->bosses[bi].blood_point[di] > 0.0) base = cat->bosses[bi].blood_point[di];
        }
    }
    int32_t alive = alive_count > 0 ? alive_count : (is_solo ? 1 : 4);
    double share = 1.0;
    if (is_solo) {
        share = 1.0;
    } else if (experimental && alive > 4 && alive <= SH_MAX_PLAYER_CAPACITY) {
        share = (double)alive;
    } else {
        int32_t capped = alive > 4 ? 4 : alive;
        share = (double)capped;
    }
    double mul = hp_mul > 0.0 ? hp_mul : 1.0;
    double res = round(base * share * mul);
    return res < 1.0 ? 1.0 : res;
}

SH_API void sh_boss_pool_init(ShSharedBossPool *pool, double max_hp) {
    if (!pool) return;
    memset(pool, 0, sizeof(*pool));
    pool->max_hp = max_hp > 1.0 ? max_hp : 1.0;
    pool->hp = pool->max_hp;
}

SH_API double sh_boss_pool_damage(ShSharedBossPool *pool, int32_t seat_or_neg1,
                                  double amount, uint8_t *out_new_hit_steps) {
    if (out_new_hit_steps) *out_new_hit_steps = 0;
    if (!pool || !isfinite(amount) || amount <= 0.0 || pool->hp <= 0.0) return 0.0;
    double dealt = (pool->hp - amount < SH_BOSS_POOL_MIN_HP) ? pool->hp : amount;
    pool->hp -= dealt;
    if (seat_or_neg1 >= 0 && seat_or_neg1 < SH_MAX_PLAYER_CAPACITY) {
        pool->by_player[seat_or_neg1] += dealt;
        static const double kSteps[SH_BOSS_HIT_STEP_COUNT] = { 0.2, 0.5, 0.8 };
        double share = pool->by_player[seat_or_neg1] / pool->max_hp;
        uint8_t newly = 0;
        for (int32_t i = 0; i < SH_BOSS_HIT_STEP_COUNT; i++) {
            uint8_t bit = (uint8_t)(1u << (unsigned)i);
            if (!(pool->hit_steps_emitted[seat_or_neg1] & bit) && share >= kSteps[i]) {
                pool->hit_steps_emitted[seat_or_neg1] |= bit;
                newly |= bit;
            }
        }
        if (out_new_hit_steps) *out_new_hit_steps = newly;
    } else {
        pool->unowned += dealt;
    }
    return dealt;
}

SH_API double sh_credit_pool_damage(ShCreditPool *cp, int32_t seat_or_neg1,
                                    double amount, uint8_t *out_new_hit_steps) {
    if (out_new_hit_steps) *out_new_hit_steps = 0;
    if (!cp || !cp->pool || !isfinite(amount) || amount <= 0.0) return 0.0;
    double before = cp->cum;
    cp->cum += amount;
    double floor_v = before > cp->acked ? before : cp->acked;
    double credit = cp->cum - floor_v;
    if (credit <= 0.0) return 0.0;
    return sh_boss_pool_damage(cp->pool, seat_or_neg1, credit, out_new_hit_steps);
}

SH_API void sh_hidden_core_init(ShHiddenCore *hc, const ShMatchRulesCatalog *cat,
                                int32_t difficulty, bool is_solo, bool experimental,
                                bool has_ai_teammate, const char *boss_id,
                                const char *hidden_boss_id) {
    (void)cat;
    if (!hc) return;
    memset(hc, 0, sizeof(*hc));
    hc->configured = true;
    hc->difficulty = difficulty;
    hc->is_solo = is_solo;
    hc->experimental = experimental;
    hc->has_ai_teammate = has_ai_teammate;
    hc->boss_round = (is_solo && difficulty == 0) ? 9 : 14;
    hc->hidden_round = (difficulty >= 1 && difficulty <= 3) ? 15 : 0;
    hc->single_threshold = SH_HIDDEN_CORE_SINGLE_DEFAULT;
    hc->multi_threshold = SH_HIDDEN_CORE_MULTI_DEFAULT;
    hc->min_team_lp_exclusive = SH_HIDDEN_CORE_MIN_LP_EXCL;
    hc->overtime_after_sec = has_ai_teammate ? SH_BOSS_OVERTIME_AI_SEC : SH_BOSS_OVERTIME_HUMAN_SEC;
    hc->overtime_drain_per_sec = SH_BOSS_OVERTIME_DRAIN_PER_SEC;
    mr_copy_cstr(hc->boss_id, sizeof(hc->boss_id), boss_id ? boss_id : "boss_1");
    mr_copy_cstr(hc->hidden_boss_id, sizeof(hc->hidden_boss_id), hidden_boss_id ? hidden_boss_id : "boss_8");
}

SH_API void sh_hidden_core_begin_final_assault(ShHiddenCore *hc, const ShMatchRulesRuntime *rt) {
    if (!hc || !rt || !rt->match) return;
    int32_t alive_seats[SH_MAX_PLAYER_CAPACITY], ac = 0;
    int32_t sum_lp = 0, sum_layers = 0;
    for (int32_t s = 0; s < rt->match->num_players; s++) {
        if (rt->match->players[s].eliminated) continue;
        alive_seats[ac++] = s;
        sum_lp += rt->match->players[s].hp;
        for (int32_t b = 0; b < rt->catalog->bond_count && b < SH_RULES_MAX_BONDS; b++) {
            if (rt->seats[s].bond_active_mask & (UINT32_C(1) << (unsigned)b)) {
                sum_layers += rt->seats[s].layers[b];
            }
        }
    }
    hc->team_lp = sum_lp;
    hc->team_max_lp = sum_lp;
    hc->frozen_layer_sum = sum_layers;
    ShRng pair_rng;
    sh_rng_init(&pair_rng, sh_secret_stream_seed(&rt->secret, "boss-pairs"));
    hc->pair_count = sh_boss_pair_players(alive_seats, ac, NULL, 0, &pair_rng, hc->pairs, SH_MAX_PLAYER_CAPACITY);
    double hp = sh_boss_pool_hp(rt->catalog, hc->boss_id, hc->difficulty, hc->is_solo, ac, hc->experimental, 1.0);
    sh_boss_pool_init(&hc->pool, hp);
}

SH_API bool sh_hidden_core_check_eligible(const ShHiddenCore *hc, int32_t layer_sum,
                                          int32_t team_lp, int32_t alive_count) {
    if (!hc || hc->hidden_round <= 0) return false;
    if (hc->difficulty < 1 || hc->difficulty > 3) return false; /* NORMAL, HARD, ABYSS */
    double scale = (hc->experimental && !hc->is_solo && alive_count > 4 && alive_count <= SH_MAX_PLAYER_CAPACITY)
        ? ((double)alive_count / 4.0) : 1.0;
    double threshold = hc->is_solo ? (double)hc->single_threshold : ((double)hc->multi_threshold * scale);
    return (double)layer_sum > threshold && team_lp > hc->min_team_lp_exclusive;
}

SH_API bool sh_hidden_core_on_final_assault_win(ShHiddenCore *hc, const ShMatchRulesRuntime *rt) {
    if (!hc || !rt || !rt->match) return false;
    hc->final_assault_won = true;
    int32_t alive_seats[SH_MAX_PLAYER_CAPACITY], ac = 0;
    for (int32_t s = 0; s < rt->match->num_players; s++) {
        if (!rt->match->players[s].eliminated) alive_seats[ac++] = s;
    }
    if (!sh_hidden_core_check_eligible(hc, hc->frozen_layer_sum, hc->team_lp, ac)) {
        hc->unlocked = false;
        return false;
    }
    hc->unlocked = true;
    hc->hidden_active = true;
    /* Hidden Core draws pairs anew with salt "boss-pairs:<hiddenRound>" & fresh pool (resets BOSS_HIT) */
    char salt[32];
    snprintf(salt, sizeof(salt), "boss-pairs:%d", hc->hidden_round);
    ShRng pair_rng;
    sh_rng_init(&pair_rng, sh_secret_stream_seed(&rt->secret, salt));
    hc->pair_count = sh_boss_pair_players(alive_seats, ac, NULL, 0, &pair_rng, hc->pairs, SH_MAX_PLAYER_CAPACITY);
    double hp = sh_boss_pool_hp(rt->catalog, hc->hidden_boss_id, hc->difficulty, hc->is_solo, ac, hc->experimental, 1.0);
    sh_boss_pool_init(&hc->pool, hp);
    return true;
}

/* --- HMAC-SHA256 Match Secret (bit-exact port of server/match/secret.js) --- */

SH_API void sh_secret_from_seed(uint32_t seed, ShMatchSecret *out) {
    if (!out) return;
    char msg[64];
    int len = snprintf(msg, sizeof(msg), "stronghold-match-secret:%u", seed);
    sh_sha256((const uint8_t *)msg, (size_t)len, out->bytes);
    sh_hex_encode(out->bytes, SH_SECRET_BYTES, out->hex, sizeof(out->hex));
}

SH_API bool sh_secret_generate(ShMatchSecret *out) {
    if (!out) return false;
    if (!sh_random_bytes(out->bytes, SH_SECRET_BYTES)) return false;
    sh_hex_encode(out->bytes, SH_SECRET_BYTES, out->hex, sizeof(out->hex));
    return true;
}

SH_API uint32_t sh_secret_stream_seed(const ShMatchSecret *secret, const char *salt) {
    if (!secret || !salt) return 0u;
    uint8_t digest[SH_SHA256_DIGEST_SIZE];
    sh_hmac_sha256(secret->bytes, SH_SECRET_BYTES, (const uint8_t *)salt, strlen(salt), digest);
    return ((uint32_t)digest[0]) | ((uint32_t)digest[1] << 8) |
           ((uint32_t)digest[2] << 16) | ((uint32_t)digest[3] << 24);
}

SH_API size_t sh_secret_tag(const ShMatchSecret *secret, const char *salt, char *out, size_t cap) {
    if (!secret || !salt || !out || cap == 0) return 0;
    char msg[128];
    int mlen = snprintf(msg, sizeof(msg), "tag:%s", salt);
    uint8_t digest[SH_SHA256_DIGEST_SIZE];
    sh_hmac_sha256(secret->bytes, SH_SECRET_BYTES, (const uint8_t *)msg, (size_t)mlen, digest);
    uint64_t v = ((uint64_t)digest[0]) | ((uint64_t)digest[1] << 8) | ((uint64_t)digest[2] << 16) |
                 ((uint64_t)digest[3] << 24) | ((uint64_t)digest[4] << 32) | ((uint64_t)digest[5] << 40);
    static const char kB36[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    char rev[16];
    size_t n = 0;
    if (v == 0) rev[n++] = '0';
    else {
        while (v > 0 && n < sizeof(rev)) {
            rev[n++] = kB36[v % 36u];
            v /= 36u;
        }
    }
    size_t written = 0;
    for (size_t i = 0; i < n && written + 1 < cap; i++) {
        out[written++] = rev[n - 1 - i];
    }
    out[written] = '\0';
    return written;
}

/* =========================================================================
 * Section 6: 自选 DIY (ShDiyLoadout) & 补位 (ShStandInResolver)
 * ========================================================================= */

static const ShDiySlotDef *mr_find_diy_slot(const ShDiyCatalog *diy, const char *slot_id, bool *out_elite) {
    if (!diy || !slot_id) return NULL;
    for (int32_t i = 0; i < diy->slot_count; i++) {
        if (strcmp(diy->slots[i].base_id, slot_id) == 0) {
            if (out_elite) *out_elite = false;
            return &diy->slots[i];
        }
        if (strcmp(diy->slots[i].golden_id, slot_id) == 0) {
            if (out_elite) *out_elite = true;
            return &diy->slots[i];
        }
    }
    return NULL;
}

static const ShBackupUnitDef *mr_find_backup_unit(const ShDiyCatalog *diy, const char *char_id) {
    if (!diy || !char_id) return NULL;
    for (int32_t i = 0; i < diy->unit_count; i++) {
        if (strcmp(diy->units[i].char_id, char_id) == 0) return &diy->units[i];
    }
    return NULL;
}

static const ShBackupFormDef *mr_find_unit_form(const ShBackupUnitDef *u, int32_t ph, int32_t lv, int32_t slv, int32_t elv) {
    if (!u) return NULL;
    char key[32];
    snprintf(key, sizeof(key), "%d/%d/%d/%d", ph, lv, slv, elv);
    for (int32_t i = 0; i < u->form_count; i++) {
        if (strcmp(u->forms[i].status_key, key) == 0) return &u->forms[i];
    }
    return NULL;
}

static const ShDiyLockedSel *mr_find_locked(const ShDiyCatalog *diy, int32_t tier, const char *char_id) {
    if (!diy || !char_id) return NULL;
    for (int32_t i = 0; i < diy->locked_count; i++) {
        if (diy->locked[i].tier == tier && strcmp(diy->locked[i].char_id, char_id) == 0) return &diy->locked[i];
    }
    return NULL;
}

static bool mr_is_owned_pool(const ShDiyCatalog *diy, const char *char_id) {
    for (int32_t i = 0; i < diy->owned_pool_count; i++) {
        if (strcmp(diy->owned_pool[i], char_id) == 0) return true;
    }
    return false;
}

static bool mr_is_collab_pick(const ShDiyCatalog *diy, const char *char_id) {
    for (int32_t i = 0; i < diy->excluded_collab_count; i++) {
        if (strcmp(diy->excluded_collab[i], char_id) == 0) return true;
    }
    return false;
}

SH_API bool sh_diy_is_module_allowed(const char *type_name) {
    if (!type_name || !*type_name) return true;
    if (mr_starts_with(type_name, "ISW-") || mr_starts_with(type_name, "SO-") || mr_starts_with(type_name, "RA-")) {
        return false;
    }
    return true;
}

SH_API bool sh_diy_is_prototype(const ShDiyCatalog *diy, int32_t tier, const char *char_id) {
    if (!diy || !char_id) return false;
    if (tier == 5) {
        for (int32_t i = 0; i < diy->proto_t5_count; i++) if (strcmp(diy->proto_t5[i], char_id) == 0) return true;
    } else if (tier == 6) {
        for (int32_t i = 0; i < diy->proto_t6_count; i++) if (strcmp(diy->proto_t6[i], char_id) == 0) return true;
    }
    return false;
}

static int32_t mr_parse_bench_key(const char *key, int32_t *out_n) {
    if (!key || !mr_starts_with(key, "diyBench_")) return 0;
    int tier = 0, n = 0;
    if (sscanf(key, "diyBench_%d_%d", &tier, &n) == 2 && (tier == 5 || tier == 6) && n >= 1 && n <= SH_DIY_BENCH_SIZE) {
        if (out_n) *out_n = n;
        return tier;
    }
    return 0;
}

static const char *mr_key_slot_id(const ShDiyCatalog *diy, const char *key, int32_t *out_tier) {
    const ShDiySlotDef *sd = mr_find_diy_slot(diy, key, NULL);
    if (sd) {
        if (out_tier) *out_tier = sd->tier;
        return sd->base_id;
    }
    int32_t bt = mr_parse_bench_key(key, NULL);
    if (bt > 0) {
        for (int32_t i = 0; i < diy->slot_count; i++) {
            if (diy->slots[i].tier == bt) {
                if (out_tier) *out_tier = bt;
                return diy->slots[i].base_id;
            }
        }
    }
    return NULL;
}

SH_API bool sh_diy_check_pick(const ShMatchRulesCatalog *cat, const char *slot_id,
                              const ShDiyPick *pick, ShDiyPick *out_normalized,
                              char *err_buf, size_t err_cap) {
    if (!cat || !slot_id || !pick || !pick->char_id[0]) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "bad DIY pick");
        return false;
    }
    const ShDiySlotDef *sd = mr_find_diy_slot(&cat->diy, slot_id, NULL);
    if (!sd) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "unknown DIY slot %s", slot_id);
        return false;
    }
    bool proto = sh_diy_is_prototype(&cat->diy, sd->tier, pick->char_id);
    if (!proto && !mr_is_owned_pool(&cat->diy, pick->char_id) && !mr_is_collab_pick(&cat->diy, pick->char_id)) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s not legal for tier %d", pick->char_id, sd->tier);
        return false;
    }

    int32_t ci_norm = sh_rules_find_chess(cat, sd->base_id);
    int32_t ci_gold = sh_rules_find_chess(cat, sd->golden_id);
    const ShBackupUnitDef *u = mr_find_backup_unit(&cat->diy, pick->char_id);
    if (ci_norm < 0 || ci_gold < 0 || !u) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s missing unit or slot record", pick->char_id);
        return false;
    }
    const ShChessRuleDef *cn = &cat->chess[ci_norm];
    const ShChessRuleDef *cg = &cat->chess[ci_gold];
    const ShBackupFormDef *fn = mr_find_unit_form(u, cn->status_phase, cn->status_level, cn->status_skill_level, cn->status_equip_level);
    const ShBackupFormDef *fg = mr_find_unit_form(u, cg->status_phase, cg->status_level, cg->status_skill_level, cg->status_equip_level);
    if (!fn || !fg) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s missing form for %s", pick->char_id, sd->base_id);
        return false;
    }

    int32_t sk_idx = pick->skill_index;
    const char *want_mod = (pick->uni_equip_id[0] && strcmp(pick->uni_equip_id, "none") != 0) ? pick->uni_equip_id : "";

    if (proto) {
        const ShDiyLockedSel *lk = mr_find_locked(&cat->diy, sd->tier, pick->char_id);
        if (!lk) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s missing locked prototype selection", pick->char_id);
            return false;
        }
        if (sk_idx >= 0 && sk_idx != lk->skill_index) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s prototype locked to skill %d", pick->char_id, lk->skill_index);
            return false;
        }
        if (pick->uni_equip_id[0] && strcmp(want_mod, lk->uni_equip_id) != 0) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s prototype locked module mismatch", pick->char_id);
            return false;
        }
        sk_idx = lk->skill_index;
        want_mod = lk->uni_equip_id;
    } else {
        if (sk_idx < 0 || sk_idx > 9) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s requires valid skillIndex", pick->char_id);
            return false;
        }
    }

    bool has_sk_n = false, has_sk_g = false;
    for (int32_t i = 0; i < fn->skill_count; i++) if (fn->skills[i].index == sk_idx) has_sk_n = true;
    for (int32_t i = 0; i < fg->skill_count; i++) if (fg->skills[i].index == sk_idx) has_sk_g = true;
    if (!has_sk_n || !has_sk_g) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s has no skill %d", pick->char_id, sk_idx);
        return false;
    }

    if (*want_mod) {
        bool has_mod = false;
        for (int32_t i = 0; i < fg->module_count; i++) {
            if (strcmp(fg->modules[i].uni_equip_id, want_mod) == 0) { has_mod = true; break; }
        }
        if (!has_mod) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s has no module %s", pick->char_id, want_mod);
            return false;
        }
    }

    if (out_normalized) {
        memset(out_normalized, 0, sizeof(*out_normalized));
        mr_copy_cstr(out_normalized->slot_key, sizeof(out_normalized->slot_key), pick->slot_key[0] ? pick->slot_key : sd->base_id);
        mr_copy_cstr(out_normalized->char_id, sizeof(out_normalized->char_id), pick->char_id);
        out_normalized->skill_index = sk_idx;
        mr_copy_cstr(out_normalized->uni_equip_id, sizeof(out_normalized->uni_equip_id), want_mod);
    }
    return true;
}

SH_API bool sh_diy_validate_loadout(const ShMatchRulesCatalog *cat, const ShDiyLoadout *loadout,
                                    ShDiyLoadout *out_clean, char *err_buf, size_t err_cap) {
    if (!cat || !loadout) return false;
    ShDiyLoadout clean;
    memset(&clean, 0, sizeof(clean));
    clean.collab_enabled = loadout->collab_enabled;

    char tier_seen[2][SH_DIY_MAX_PICKS][SH_RULES_ID_MAX];
    int32_t tier_seen_cnt[2] = {0, 0};
    char owned_seen[SH_DIY_MAX_PICKS][SH_RULES_ID_MAX];
    int32_t owned_cnt = 0;

    for (int32_t i = 0; i < loadout->pick_count && i < SH_DIY_MAX_PICKS; i++) {
        const ShDiyPick *p = &loadout->picks[i];
        int32_t tier = 0;
        const char *at = mr_key_slot_id(&cat->diy, p->slot_key, &tier);
        if (!at || (tier != 5 && tier != 6)) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "unknown slot %s", p->slot_key);
            return false;
        }
        ShDiyPick norm;
        if (!sh_diy_check_pick(cat, at, p, &norm, err_buf, err_cap)) return false;

        if (!loadout->collab_enabled && mr_is_collab_pick(&cat->diy, norm.char_id)) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s is a collab op (disabled)", norm.char_id);
            return false;
        }
        /* Check module typeName gate (reject ISW-/SO-/RA-) */
        if (norm.uni_equip_id[0]) {
            const ShDiySlotDef *sd = mr_find_diy_slot(&cat->diy, at, NULL);
            int32_t cig = sd ? sh_rules_find_chess(cat, sd->golden_id) : -1;
            const ShBackupUnitDef *u = mr_find_backup_unit(&cat->diy, norm.char_id);
            if (cig >= 0 && u) {
                const ShChessRuleDef *cg = &cat->chess[cig];
                const ShBackupFormDef *fg = mr_find_unit_form(u, cg->status_phase, cg->status_level, cg->status_skill_level, cg->status_equip_level);
                for (int32_t m = 0; fg && m < fg->module_count; m++) {
                    if (strcmp(fg->modules[m].uni_equip_id, norm.uni_equip_id) == 0) {
                        if (!sh_diy_is_module_allowed(fg->modules[m].type_name)) {
                            if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s module %s (%s) not allowed in DIY", norm.char_id, norm.uni_equip_id, fg->modules[m].type_name);
                            return false;
                        }
                    }
                }
            }
        }
        /* Same operator cannot fill two slots of same tier */
        int32_t ti = (tier == 5) ? 0 : 1;
        for (int32_t j = 0; j < tier_seen_cnt[ti]; j++) {
            if (strcmp(tier_seen[ti][j], norm.char_id) == 0) {
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s duplicated in tier %d", norm.char_id, tier);
                return false;
            }
        }
        mr_copy_cstr(tier_seen[ti][tier_seen_cnt[ti]++], SH_RULES_ID_MAX, norm.char_id);
        /* Owned operator fills at most 1 slot across all tiers (prototypes may fill t5 + t6) */
        if (!sh_diy_is_prototype(&cat->diy, tier, norm.char_id)) {
            for (int32_t j = 0; j < owned_cnt; j++) {
                if (strcmp(owned_seen[j], norm.char_id) == 0) {
                    if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s owned op in multiple slots", norm.char_id);
                    return false;
                }
            }
            mr_copy_cstr(owned_seen[owned_cnt++], SH_RULES_ID_MAX, norm.char_id);
        }
        clean.picks[clean.pick_count++] = norm;
    }
    if (out_clean) *out_clean = clean;
    return true;
}

static bool mr_diy_pick_all_bonds_off(const ShDiyCatalog *diy, const char *char_id,
                                      const char *const *off_bonds, int32_t off_cnt) {
    if (!diy || !char_id || !off_bonds || off_cnt <= 0) return false;
    for (int32_t i = 0; i < diy->operator_count; i++) {
        if (strcmp(diy->operators[i].char_id, char_id) != 0) continue;
        if (diy->operators[i].bond_count == 0) return false;
        for (int32_t b = 0; b < diy->operators[i].bond_count; b++) {
            bool is_off = false;
            for (int32_t o = 0; o < off_cnt; o++) {
                if (off_bonds[o] && strcmp(off_bonds[o], diy->operators[i].bond_ids[b]) == 0) { is_off = true; break; }
            }
            if (!is_off) return false;
        }
        return true;
    }
    return false;
}

SH_API int32_t sh_diy_resolve_slots(const ShMatchRulesCatalog *cat, const ShDiyLoadout *preset,
                                    const char *const *off_bonds, int32_t off_bond_count,
                                    ShDiyPick *out_slots, int32_t max_slots) {
    if (!cat || !preset || !out_slots || max_slots <= 0) return 0;
    int32_t out_n = 0;
    static const int32_t kTiers[2] = { 5, 6 };
    for (int32_t ti = 0; ti < 2; ti++) {
        int32_t tier = kTiers[ti];
        const char *tier_slots[SH_DIY_MAX_SLOTS];
        int32_t slot_cnt = 0;
        for (int32_t i = 0; i < cat->diy.slot_count; i++) {
            if (cat->diy.slots[i].tier == tier) tier_slots[slot_cnt++] = cat->diy.slots[i].base_id;
        }
        if (slot_cnt == 0) continue;

        /* Collect candidates of this tier in preset order: slots first, then diyBench_<tier>_1..2 */
        ShDiyPick cands[SH_DIY_MAX_PICKS];
        int32_t cc = 0;
        for (int32_t s = 0; s < slot_cnt; s++) {
            for (int32_t p = 0; p < preset->pick_count; p++) {
                if (strcmp(preset->picks[p].slot_key, tier_slots[s]) == 0) {
                    cands[cc++] = preset->picks[p];
                    break;
                }
            }
        }
        for (int32_t b = 1; b <= SH_DIY_BENCH_SIZE; b++) {
            char bkey[32];
            snprintf(bkey, sizeof(bkey), "diyBench_%d_%d", tier, b);
            for (int32_t p = 0; p < preset->pick_count; p++) {
                if (strcmp(preset->picks[p].slot_key, bkey) == 0) {
                    cands[cc++] = preset->picks[p];
                    break;
                }
            }
        }
        if (cc == 0) continue;

        int32_t take = cc < slot_cnt ? cc : slot_cnt;
        /* Deprioritize candidates whose every bond is off this match */
        bool selected[SH_DIY_MAX_PICKS] = {false};
        int32_t sel_cnt = 0;
        for (int32_t i = 0; i < cc && sel_cnt < take; i++) {
            if (!mr_diy_pick_all_bonds_off(&cat->diy, cands[i].char_id, off_bonds, off_bond_count)) {
                selected[i] = true; sel_cnt++;
            }
        }
        for (int32_t i = 0; i < cc && sel_cnt < take; i++) {
            if (!selected[i]) { selected[i] = true; sel_cnt++; }
        }

        /* Keep slotted chosen candidates in their slots; fill remaining free slots with chosen bench picks */
        bool slot_filled[SH_DIY_MAX_SLOTS] = {false};
        ShDiyPick placed[SH_DIY_MAX_SLOTS];
        bool cand_placed[SH_DIY_MAX_PICKS] = {false};
        for (int32_t s = 0; s < slot_cnt; s++) {
            for (int32_t i = 0; i < cc; i++) {
                if (selected[i] && strcmp(cands[i].slot_key, tier_slots[s]) == 0) {
                    placed[s] = cands[i];
                    slot_filled[s] = true;
                    cand_placed[i] = true;
                    break;
                }
            }
        }
        for (int32_t i = 0; i < cc; i++) {
            if (!selected[i] || cand_placed[i]) continue;
            for (int32_t s = 0; s < slot_cnt; s++) {
                if (!slot_filled[s]) {
                    placed[s] = cands[i];
                    mr_copy_cstr(placed[s].slot_key, sizeof(placed[s].slot_key), tier_slots[s]);
                    slot_filled[s] = true;
                    cand_placed[i] = true;
                    break;
                }
            }
        }
        for (int32_t s = 0; s < slot_cnt && out_n < max_slots; s++) {
            if (slot_filled[s]) out_slots[out_n++] = placed[s];
        }
    }
    return out_n;
}

static void mr_compose_unit_record(const ShChessRuleDef *identity, const ShBackupUnitDef *unit,
                                   const ShBackupFormDef *form, int32_t skill_index,
                                   const char *module_id, const char *stand_in_for,
                                   const char *diy_for, bool is_diy_proto,
                                   const char (*override_bonds)[32], int32_t override_bond_cnt,
                                   ShResolvedUnitRecord *out) {
    memset(out, 0, sizeof(*out));
    out->valid = true;
    out->is_golden = identity->is_golden;
    mr_copy_cstr(out->chess_id, sizeof(out->chess_id), identity->chess_id);
    mr_copy_cstr(out->base_id, sizeof(out->base_id), identity->base_id);
    mr_copy_cstr(out->golden_id, sizeof(out->golden_id), identity->golden_id);
    out->tier = identity->tier;
    out->price = identity->price;
    out->sell_price = identity->sell_price;

    if (diy_for && *diy_for) {
        out->is_diy = true;
        out->is_diy_proto = is_diy_proto;
        mr_copy_cstr(out->diy_for, sizeof(out->diy_for), diy_for);
        out->garrison_count = 0; /* PRTS: DIY operators never carry garrisons */
    } else {
        out->garrison_count = identity->garrison_count;
        for (int32_t i = 0; i < identity->garrison_count && i < 4; i++) {
            mr_copy_cstr(out->garrison_ids[i], 32, identity->garrison_ids[i]);
        }
    }
    if (stand_in_for && *stand_in_for) {
        out->is_stand_in = true;
        mr_copy_cstr(out->stand_in_for, sizeof(out->stand_in_for), stand_in_for);
    }

    if (override_bonds && override_bond_cnt >= 0) {
        out->bond_count = override_bond_cnt > 6 ? 6 : override_bond_cnt;
        for (int32_t i = 0; i < out->bond_count; i++) mr_copy_cstr(out->bond_ids[i], 32, override_bonds[i]);
    } else {
        out->bond_count = identity->bond_count > 6 ? 6 : identity->bond_count;
        for (int32_t i = 0; i < out->bond_count; i++) mr_copy_cstr(out->bond_ids[i], 32, identity->bond_ids[i]);
    }

    mr_copy_cstr(out->char_id, sizeof(out->char_id), unit->char_id);
    mr_copy_cstr(out->name, sizeof(out->name), unit->name);
    mr_copy_cstr(out->profession, sizeof(out->profession), unit->profession);
    mr_copy_cstr(out->position, sizeof(out->position), unit->position);
    out->skill_index = skill_index;
    out->stats = form->stats;

    if (module_id && *module_id) {
        mr_copy_cstr(out->uni_equip_id, sizeof(out->uni_equip_id), module_id);
        if (identity->status_equip_level > 0) {
            for (int32_t i = 0; i < form->module_count; i++) {
                if (strcmp(form->modules[i].uni_equip_id, module_id) == 0) {
                    const ShUnitStatsLite *d = &form->modules[i].attr_delta;
                    out->stats.max_hp += d->max_hp;
                    out->stats.atk += d->atk;
                    out->stats.def += d->def;
                    out->stats.res += d->res;
                    out->stats.aspd += d->aspd;
                    out->stats.bat += d->bat;
                    out->stats.cost += d->cost;
                    out->stats.block_cnt += d->block_cnt;
                    out->stats.respawn_time += d->respawn_time;
                    out->module_active = true;
                    break;
                }
            }
        }
    }

    /* Tokens sorted with locale-independent naturalCompare */
    out->token_count = form->token_count < SH_DIY_MAX_TOKENS_PER_FORM ? form->token_count : SH_DIY_MAX_TOKENS_PER_FORM;
    for (int32_t i = 0; i < out->token_count; i++) {
        mr_copy_cstr(out->tokens[i], SH_RULES_ID_MAX, form->tokens[i]);
    }
    for (int32_t i = 0; i < out->token_count; i++) {
        for (int32_t j = i + 1; j < out->token_count; j++) {
            if (sh_standin_natural_compare(out->tokens[i], out->tokens[j]) > 0) {
                char tmp[SH_RULES_ID_MAX];
                memcpy(tmp, out->tokens[i], SH_RULES_ID_MAX);
                memcpy(out->tokens[i], out->tokens[j], SH_RULES_ID_MAX);
                memcpy(out->tokens[j], tmp, SH_RULES_ID_MAX);
            }
        }
    }
}

SH_API bool sh_diy_compose_record(const ShMatchRulesCatalog *cat, const char *slot_id,
                                  const ShDiyPick *pick, bool elite,
                                  ShResolvedUnitRecord *out_rec) {
    if (!cat || !slot_id || !pick || !out_rec) return false;
    bool slot_is_elite = false;
    const ShDiySlotDef *sd = mr_find_diy_slot(&cat->diy, slot_id, &slot_is_elite);
    if (!sd) return false;
    ShDiyPick norm;
    if (!sh_diy_check_pick(cat, sd->base_id, pick, &norm, NULL, 0)) return false;

    const char *rec_id = (elite || slot_is_elite) ? sd->golden_id : sd->base_id;
    int32_t ci = sh_rules_find_chess(cat, rec_id);
    if (ci < 0) return false;
    const ShChessRuleDef *slot_rec = &cat->chess[ci];
    const ShBackupUnitDef *u = mr_find_backup_unit(&cat->diy, norm.char_id);
    if (!u) return false;
    const ShBackupFormDef *fm = mr_find_unit_form(u, slot_rec->status_phase, slot_rec->status_level,
                                                  slot_rec->status_skill_level, slot_rec->status_equip_level);
    if (!fm) return false;

    const char (*bonds)[32] = NULL;
    int32_t bond_cnt = 0;
    for (int32_t i = 0; i < cat->diy.operator_count; i++) {
        if (strcmp(cat->diy.operators[i].char_id, norm.char_id) == 0) {
            bonds = cat->diy.operators[i].bond_ids;
            bond_cnt = cat->diy.operators[i].bond_count;
            break;
        }
    }
    bool proto = sh_diy_is_prototype(&cat->diy, sd->tier, norm.char_id);
    mr_compose_unit_record(slot_rec, u, fm, norm.skill_index, norm.uni_equip_id,
                           NULL, sd->base_id, proto, bonds, bond_cnt, out_rec);
    return true;
}

/* --- Stand-in (补位) --- */

SH_API bool sh_standin_is_droppable(const ShChessRuleDef *chess) {
    if (!chess) return false;
    if (!chess->has_backup || chess->is_golden || chess->is_diy) return false;
    if (strcmp(chess->chess_type, "NORMAL") != 0) return false;
    if (chess->base_id[0] && strcmp(chess->base_id, chess->chess_id) != 0) return false;
    if (!chess->backup_char_id[0] || strcmp(chess->backup_char_id, chess->char_id) == 0) return false;
    return true;
}

static int mr_nat_rank(unsigned char c) {
    if (c >= '0' && c <= '9') return 1;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return 2;
    return 0;
}

static unsigned char mr_nat_lower(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + 32) : c;
}

SH_API int32_t sh_standin_natural_compare(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    size_t i = 0, j = 0;
    int32_t tie = 0;
    size_t lx = strlen(a), ly = strlen(b);
    while (i < lx && j < ly) {
        unsigned char cx = (unsigned char)a[i], cy = (unsigned char)b[j];
        if (mr_nat_rank(cx) == 1 && mr_nat_rank(cy) == 1) {
            size_t ei = i, ej = j;
            while (ei < lx && mr_nat_rank((unsigned char)a[ei]) == 1) ei++;
            while (ej < ly && mr_nat_rank((unsigned char)b[ej]) == 1) ej++;
            size_t si = i, sj = j;
            while (si + 1 < ei && a[si] == '0') si++;
            while (sj + 1 < ej && b[sj] == '0') sj++;
            if ((ei - si) != (ej - sj)) return (ei - si) < (ej - sj) ? -1 : 1;
            for (size_t k = 0; k < ei - si; k++) {
                if (a[si + k] != b[sj + k]) return (unsigned char)a[si + k] - (unsigned char)b[sj + k];
            }
            if (tie == 0) tie = (int32_t)((ei - i) - (ej - j));
            i = ei; j = ej;
            continue;
        }
        int r = mr_nat_rank(cx) - mr_nat_rank(cy);
        if (r != 0) return r;
        int d = (int)mr_nat_lower(cx) - (int)mr_nat_lower(cy);
        if (d != 0) return d;
        if (tie == 0) tie = (int)cx - (int)cy;
        i++; j++;
    }
    if ((lx - i) != (ly - j)) return (lx - i) < (ly - j) ? -1 : 1;
    return tie;
}

SH_API void sh_standin_mark_dropped(ShStandInResolver *res, const char *base_chess_id) {
    if (!res || !base_chess_id || !*base_chess_id) return;
    if (sh_standin_is_dropped(res, base_chess_id)) return;
    if (res->dropped_count >= SH_STANDIN_MAX_DROPPED) return;
    mr_copy_cstr(res->dropped_chess[res->dropped_count++], SH_RULES_ID_MAX, base_chess_id);
}

SH_API bool sh_standin_is_dropped(const ShStandInResolver *res, const char *base_chess_id) {
    if (!res || !base_chess_id) return false;
    for (int32_t i = 0; i < res->dropped_count; i++) {
        if (strcmp(res->dropped_chess[i], base_chess_id) == 0) return true;
    }
    return false;
}

SH_API bool sh_standin_resolve(const ShMatchRulesCatalog *cat, const ShStandInResolver *res,
                               const char *chess_id, ShResolvedUnitRecord *out_rec) {
    if (!cat || !chess_id || !out_rec) return false;
    int32_t ci = sh_rules_find_chess(cat, chess_id);
    if (ci < 0) return false;
    const ShChessRuleDef *ch = &cat->chess[ci];

    const char *base_key = ch->base_id[0] ? ch->base_id : ch->chess_id;
    bool dropped = res && sh_standin_is_dropped(res, base_key);
    if (dropped && ch->has_backup && strcmp(ch->chess_type, "NORMAL") == 0 &&
        ch->backup_char_id[0] && strcmp(ch->backup_char_id, ch->char_id) != 0) {
        const ShBackupUnitDef *u = mr_find_backup_unit(&cat->diy, ch->backup_char_id);
        const ShBackupFormDef *fm = u ? mr_find_unit_form(u, ch->status_phase, ch->status_level,
                                                          ch->status_skill_level, ch->status_equip_level) : NULL;
        if (u && fm) {
            mr_compose_unit_record(ch, u, fm, ch->backup_skill_index, ch->backup_uni_equip_id,
                                   ch->char_id, NULL, false, NULL, -1, out_rec);
            return true;
        }
    }

    /* Not stand-in: return original chess identity */
    memset(out_rec, 0, sizeof(*out_rec));
    out_rec->valid = true;
    out_rec->is_golden = ch->is_golden;
    out_rec->is_diy = ch->is_diy;
    mr_copy_cstr(out_rec->chess_id, sizeof(out_rec->chess_id), ch->chess_id);
    mr_copy_cstr(out_rec->base_id, sizeof(out_rec->base_id), ch->base_id);
    mr_copy_cstr(out_rec->golden_id, sizeof(out_rec->golden_id), ch->golden_id);
    mr_copy_cstr(out_rec->char_id, sizeof(out_rec->char_id), ch->char_id);
    mr_copy_cstr(out_rec->name, sizeof(out_rec->name), ch->name);
    out_rec->tier = ch->tier;
    out_rec->price = ch->price;
    out_rec->sell_price = ch->sell_price;
    out_rec->bond_count = ch->bond_count;
    for (int32_t i = 0; i < ch->bond_count && i < 6; i++) mr_copy_cstr(out_rec->bond_ids[i], 32, ch->bond_ids[i]);
    out_rec->garrison_count = ch->garrison_count;
    for (int32_t i = 0; i < ch->garrison_count && i < 4; i++) mr_copy_cstr(out_rec->garrison_ids[i], 32, ch->garrison_ids[i]);
    return true;
}
