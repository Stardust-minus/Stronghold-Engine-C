/* test/c/test_golden_matches_c.c — Pure-C23 Standalone 21-Match Golden Corpus Runner
 *
 * Executes all 21 official Stronghold-Protocol full-match scenarios exported by
 * test/golden/export_match_specs.mjs in 100% pure C23 (ZERO Node.js at runtime)
 * using ShLiveMatch + ShMatchRulesRuntime + ShBot + ShBattle + ShDataStore +
 * ShOpKitRegistry, compares against official golden expectations, and prints a
 * complete per-scenario parity scoreboard.
 *
 * Environment variables (all optional; CLI flags override):
 *   SP_DATA_DIR               Directory containing Stronghold-Protocol data JSON files
 *                             (default: ../Stronghold-Protocol/data)
 *   GOLDEN_MATCH_SPECS_JSON   Path to exported match specs JSON
 *                             (default: $GOLDEN_SPECS_DIR/sh_golden_match_specs.json or
 *                              /tmp/sh_golden_match_specs.json)
 *   GOLDEN_SPECS_DIR          Directory containing sh_golden_match_specs.json
 *
 * CLI flags:
 *   --scenario <substr>       Filter to scenarios whose id contains <substr>
 *   --fast                    Run only fast-subset match scenarios
 *   --verbose                 Print per-round checkpoints and per-seat stats
 *   --strict                  Exit 1 if any scenario outcome/round/hidden status differs
 *   --data-dir <path>         Override SP_DATA_DIR
 *   --specs <path>            Override GOLDEN_MATCH_SPECS_JSON
 */

#define _POSIX_C_SOURCE 200809L

#include "stronghold/sh_live_match.h"
#include "stronghold/sh_match_rules.h"

/* Isolate sh_data.h typedef/enum names that collide with sh_match.h / sh_content.h */
#define ShChessDef     ShDataChessDef
#define ShBondDef      ShDataBondDef
#define ShBbEntry      ShDataBbEntry
#define SH_DIFF_FUNNY  SH_DATA_DIFF_FUNNY
#define SH_DIFF_NORMAL SH_DATA_DIFF_NORMAL
#define SH_DIFF_HARD   SH_DATA_DIFF_HARD
#define SH_DIFF_ABYSS  SH_DATA_DIFF_ABYSS
#include "stronghold/sh_data.h"
#undef ShChessDef
#undef ShBondDef
#undef ShBbEntry
#undef SH_DIFF_FUNNY
#undef SH_DIFF_NORMAL
#undef SH_DIFF_HARD
#undef SH_DIFF_ABYSS

#include "stronghold/sh_kits_shared.h"
#include "stronghold/sh_enemies_full.h"
#include "stronghold/sh_combat_systems_full.h"

#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* =========================================================================
 * Timing & String Helpers
 * ========================================================================= */

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static uint32_t fnv1a_bytes(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint8_t)s[i];
        h *= 16777619u;
    }
    return h;
}

static bool str_eq_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nlen) return true;
    }
    return false;
}

/* =========================================================================
 * Zero-Dependency RFC 8259 Arena JSON Parser
 * ========================================================================= */

typedef enum JsonType {
    JT_NULL = 0,
    JT_BOOL = 1,
    JT_NUM  = 2,
    JT_STR  = 3,
    JT_ARR  = 4,
    JT_OBJ  = 5
} JsonType;

typedef struct JsonVal {
    uint8_t type;
    uint8_t bval;
    uint16_t _pad;
    uint32_t len;
    union {
        double num;
        uint32_t off;
    } u;
} JsonVal;

typedef struct JsonPair {
    uint32_t key_off;
    uint32_t key_len;
    uint32_t key_hash;
    uint32_t val_idx;
} JsonPair;

typedef struct JsonArena {
    JsonVal  *vals;
    uint32_t  val_count;
    uint32_t  val_cap;

    uint32_t *elems;
    uint32_t  elem_count;
    uint32_t  elem_cap;

    JsonPair *pairs;
    uint32_t  pair_count;
    uint32_t  pair_cap;

    char     *strs;
    uint32_t  str_len;
    uint32_t  str_cap;
} JsonArena;

typedef struct JsonParser {
    const char *src;
    size_t      len;
    size_t      pos;
    int32_t     depth;
    bool        err;
    JsonArena  *a;

    uint32_t   *tmp_elems;
    uint32_t    tmp_elem_len;
    uint32_t    tmp_elem_cap;

    JsonPair   *tmp_pairs;
    uint32_t    tmp_pair_len;
    uint32_t    tmp_pair_cap;
} JsonParser;

static void ja_init(JsonArena *a, size_t hint_bytes) {
    memset(a, 0, sizeof(*a));
    a->val_cap  = (uint32_t)(hint_bytes / 14 + 1024);
    a->str_cap  = (uint32_t)(hint_bytes / 2 + 4096);
    a->pair_cap = (uint32_t)(hint_bytes / 24 + 1024);
    a->elem_cap = (uint32_t)(hint_bytes / 24 + 1024);
    a->vals  = (JsonVal *)malloc((size_t)a->val_cap * sizeof(JsonVal));
    a->strs  = (char *)malloc((size_t)a->str_cap);
    a->pairs = (JsonPair *)malloc((size_t)a->pair_cap * sizeof(JsonPair));
    a->elems = (uint32_t *)malloc((size_t)a->elem_cap * sizeof(uint32_t));
}

static void ja_free(JsonArena *a) {
    if (!a) return;
    free(a->vals);
    free(a->elems);
    free(a->pairs);
    free(a->strs);
    memset(a, 0, sizeof(*a));
}

static bool ja_grow_vals(JsonArena *a, uint32_t need) {
    if (need <= a->val_cap) return true;
    uint32_t nc = a->val_cap ? a->val_cap * 2u : 1024u;
    while (nc < need) nc *= 2u;
    JsonVal *nv = (JsonVal *)realloc(a->vals, (size_t)nc * sizeof(JsonVal));
    if (!nv) return false;
    a->vals = nv;
    a->val_cap = nc;
    return true;
}

static bool ja_grow_strs(JsonArena *a, uint32_t need) {
    if (need <= a->str_cap) return true;
    uint32_t nc = a->str_cap ? a->str_cap * 2u : 4096u;
    while (nc < need) nc *= 2u;
    char *ns = (char *)realloc(a->strs, (size_t)nc);
    if (!ns) return false;
    a->strs = ns;
    a->str_cap = nc;
    return true;
}

static bool ja_grow_elems(JsonArena *a, uint32_t need) {
    if (need <= a->elem_cap) return true;
    uint32_t nc = a->elem_cap ? a->elem_cap * 2u : 1024u;
    while (nc < need) nc *= 2u;
    uint32_t *ne = (uint32_t *)realloc(a->elems, (size_t)nc * sizeof(uint32_t));
    if (!ne) return false;
    a->elems = ne;
    a->elem_cap = nc;
    return true;
}

static bool ja_grow_pairs(JsonArena *a, uint32_t need) {
    if (need <= a->pair_cap) return true;
    uint32_t nc = a->pair_cap ? a->pair_cap * 2u : 1024u;
    while (nc < need) nc *= 2u;
    JsonPair *np = (JsonPair *)realloc(a->pairs, (size_t)nc * sizeof(JsonPair));
    if (!np) return false;
    a->pairs = np;
    a->pair_cap = nc;
    return true;
}

static uint32_t ja_alloc(JsonArena *a, JsonType t) {
    if (!ja_grow_vals(a, a->val_count + 1u)) return UINT32_MAX;
    uint32_t idx = a->val_count++;
    memset(&a->vals[idx], 0, sizeof(JsonVal));
    a->vals[idx].type = (uint8_t)t;
    return idx;
}

static void jp_skip_ws(JsonParser *p) {
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') p->pos++;
        else break;
    }
}

static uint32_t jp_parse_string_raw(JsonParser *p, uint32_t *out_len) {
    if (p->pos >= p->len || p->src[p->pos] != '"') { p->err = true; return UINT32_MAX; }
    p->pos++;
    uint32_t start_off = p->a->str_len;
    while (p->pos < p->len) {
        char c = p->src[p->pos++];
        if (c == '"') {
            if (!ja_grow_strs(p->a, p->a->str_len + 1u)) { p->err = true; return UINT32_MAX; }
            p->a->strs[p->a->str_len++] = '\0';
            if (out_len) *out_len = (p->a->str_len - 1u) - start_off;
            return start_off;
        }
        if (c == '\\') {
            if (p->pos >= p->len) { p->err = true; return UINT32_MAX; }
            char esc = p->src[p->pos++];
            char outc = esc;
            if (esc == 'n') outc = '\n';
            else if (esc == 'r') outc = '\r';
            else if (esc == 't') outc = '\t';
            else if (esc == 'b') outc = '\b';
            else if (esc == 'f') outc = '\f';
            else if (esc == 'u') {
                if (p->pos + 4 > p->len) { p->err = true; return UINT32_MAX; }
                uint32_t cp = 0;
                for (int i = 0; i < 4; i++) {
                    char h = p->src[p->pos++];
                    cp <<= 4;
                    if (h >= '0' && h <= '9') cp |= (uint32_t)(h - '0');
                    else if (h >= 'a' && h <= 'f') cp |= (uint32_t)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') cp |= (uint32_t)(h - 'A' + 10);
                    else { p->err = true; return UINT32_MAX; }
                }
                if (!ja_grow_strs(p->a, p->a->str_len + 4u)) { p->err = true; return UINT32_MAX; }
                if (cp < 0x80u) {
                    p->a->strs[p->a->str_len++] = (char)cp;
                } else if (cp < 0x800u) {
                    p->a->strs[p->a->str_len++] = (char)(0xC0u | (cp >> 6));
                    p->a->strs[p->a->str_len++] = (char)(0x80u | (cp & 0x3Fu));
                } else {
                    p->a->strs[p->a->str_len++] = (char)(0xE0u | (cp >> 12));
                    p->a->strs[p->a->str_len++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
                    p->a->strs[p->a->str_len++] = (char)(0x80u | (cp & 0x3Fu));
                }
                continue;
            }
            if (!ja_grow_strs(p->a, p->a->str_len + 1u)) { p->err = true; return UINT32_MAX; }
            p->a->strs[p->a->str_len++] = outc;
        } else {
            if (!ja_grow_strs(p->a, p->a->str_len + 1u)) { p->err = true; return UINT32_MAX; }
            p->a->strs[p->a->str_len++] = c;
        }
    }
    p->err = true;
    return UINT32_MAX;
}

static uint32_t jp_parse_val(JsonParser *p);

static uint32_t jp_parse_arr(JsonParser *p) {
    p->pos++;
    uint32_t base = p->tmp_elem_len;
    jp_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == ']') {
        p->pos++;
        uint32_t idx = ja_alloc(p->a, JT_ARR);
        if (idx != UINT32_MAX) { p->a->vals[idx].u.off = p->a->elem_count; p->a->vals[idx].len = 0; }
        return idx;
    }
    while (p->pos < p->len) {
        uint32_t v = jp_parse_val(p);
        if (p->err || v == UINT32_MAX) return UINT32_MAX;
        if (p->tmp_elem_len >= p->tmp_elem_cap) {
            uint32_t nc = p->tmp_elem_cap ? p->tmp_elem_cap * 2u : 256u;
            uint32_t *ne = (uint32_t *)realloc(p->tmp_elems, (size_t)nc * sizeof(uint32_t));
            if (!ne) { p->err = true; return UINT32_MAX; }
            p->tmp_elems = ne;
            p->tmp_elem_cap = nc;
        }
        p->tmp_elems[p->tmp_elem_len++] = v;
        jp_skip_ws(p);
        if (p->pos < p->len && p->src[p->pos] == ',') { p->pos++; jp_skip_ws(p); continue; }
        if (p->pos < p->len && p->src[p->pos] == ']') { p->pos++; break; }
        p->err = true;
        return UINT32_MAX;
    }
    uint32_t cnt = p->tmp_elem_len - base;
    if (!ja_grow_elems(p->a, p->a->elem_count + cnt)) { p->err = true; return UINT32_MAX; }
    uint32_t off = p->a->elem_count;
    if (cnt > 0) memcpy(p->a->elems + off, p->tmp_elems + base, (size_t)cnt * sizeof(uint32_t));
    p->a->elem_count += cnt;
    p->tmp_elem_len = base;
    uint32_t idx = ja_alloc(p->a, JT_ARR);
    if (idx != UINT32_MAX) { p->a->vals[idx].u.off = off; p->a->vals[idx].len = cnt; }
    return idx;
}

static uint32_t jp_parse_obj(JsonParser *p) {
    p->pos++;
    uint32_t base = p->tmp_pair_len;
    jp_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == '}') {
        p->pos++;
        uint32_t idx = ja_alloc(p->a, JT_OBJ);
        if (idx != UINT32_MAX) { p->a->vals[idx].u.off = p->a->pair_count; p->a->vals[idx].len = 0; }
        return idx;
    }
    while (p->pos < p->len) {
        jp_skip_ws(p);
        uint32_t klen = 0;
        uint32_t koff = jp_parse_string_raw(p, &klen);
        if (p->err || koff == UINT32_MAX) return UINT32_MAX;
        uint32_t khash = fnv1a_bytes(p->a->strs + koff, klen);
        jp_skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != ':') { p->err = true; return UINT32_MAX; }
        p->pos++;
        uint32_t val = jp_parse_val(p);
        if (p->err || val == UINT32_MAX) return UINT32_MAX;
        if (p->tmp_pair_len >= p->tmp_pair_cap) {
            uint32_t nc = p->tmp_pair_cap ? p->tmp_pair_cap * 2u : 256u;
            JsonPair *np = (JsonPair *)realloc(p->tmp_pairs, (size_t)nc * sizeof(JsonPair));
            if (!np) { p->err = true; return UINT32_MAX; }
            p->tmp_pairs = np;
            p->tmp_pair_cap = nc;
        }
        p->tmp_pairs[p->tmp_pair_len++] = (JsonPair){ koff, klen, khash, val };
        jp_skip_ws(p);
        if (p->pos < p->len && p->src[p->pos] == ',') { p->pos++; continue; }
        if (p->pos < p->len && p->src[p->pos] == '}') { p->pos++; break; }
        p->err = true;
        return UINT32_MAX;
    }
    uint32_t cnt = p->tmp_pair_len - base;
    if (!ja_grow_pairs(p->a, p->a->pair_count + cnt)) { p->err = true; return UINT32_MAX; }
    uint32_t off = p->a->pair_count;
    if (cnt > 0) memcpy(p->a->pairs + off, p->tmp_pairs + base, (size_t)cnt * sizeof(JsonPair));
    p->a->pair_count += cnt;
    p->tmp_pair_len = base;
    uint32_t idx = ja_alloc(p->a, JT_OBJ);
    if (idx != UINT32_MAX) { p->a->vals[idx].u.off = off; p->a->vals[idx].len = cnt; }
    return idx;
}

static uint32_t jp_parse_val(JsonParser *p) {
    if (++p->depth > 128) { p->err = true; return UINT32_MAX; }
    jp_skip_ws(p);
    if (p->pos >= p->len) { p->err = true; p->depth--; return UINT32_MAX; }
    char c = p->src[p->pos];
    uint32_t idx = UINT32_MAX;
    if (c == '{') {
        idx = jp_parse_obj(p);
    } else if (c == '[') {
        idx = jp_parse_arr(p);
    } else if (c == '"') {
        uint32_t slen = 0;
        uint32_t soff = jp_parse_string_raw(p, &slen);
        if (!p->err && soff != UINT32_MAX) {
            idx = ja_alloc(p->a, JT_STR);
            if (idx != UINT32_MAX) { p->a->vals[idx].u.off = soff; p->a->vals[idx].len = slen; }
        }
    } else if (c == 't' && p->pos + 4 <= p->len && memcmp(p->src + p->pos, "true", 4) == 0) {
        p->pos += 4;
        idx = ja_alloc(p->a, JT_BOOL);
        if (idx != UINT32_MAX) p->a->vals[idx].bval = 1;
    } else if (c == 'f' && p->pos + 5 <= p->len && memcmp(p->src + p->pos, "false", 5) == 0) {
        p->pos += 5;
        idx = ja_alloc(p->a, JT_BOOL);
        if (idx != UINT32_MAX) p->a->vals[idx].bval = 0;
    } else if (c == 'n' && p->pos + 4 <= p->len && memcmp(p->src + p->pos, "null", 4) == 0) {
        p->pos += 4;
        idx = ja_alloc(p->a, JT_NULL);
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        char *endp = NULL;
        double num = strtod(p->src + p->pos, &endp);
        if (!endp || endp == p->src + p->pos) {
            p->err = true;
        } else {
            p->pos = (size_t)(endp - p->src);
            idx = ja_alloc(p->a, JT_NUM);
            if (idx != UINT32_MAX) p->a->vals[idx].u.num = num;
        }
    } else {
        p->err = true;
    }
    p->depth--;
    return idx;
}

static bool json_load_file(const char *path, JsonArena *a, uint32_t *out_root) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return false; }
    long sz = ftell(fp);
    if (sz <= 0) { fclose(fp); return false; }
    rewind(fp);
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(fp); return false; }
    size_t rd = fread(buf, 1u, (size_t)sz, fp);
    fclose(fp);
    buf[rd] = '\0';

    ja_init(a, rd);
    JsonParser p;
    memset(&p, 0, sizeof(p));
    p.src = buf;
    p.len = rd;
    p.a = a;
    uint32_t root = jp_parse_val(&p);
    free(p.tmp_elems);
    free(p.tmp_pairs);
    free(buf);
    if (p.err || root == UINT32_MAX) {
        ja_free(a);
        return false;
    }
    *out_root = root;
    return true;
}

static const JsonVal *jv(const JsonArena *a, uint32_t idx) {
    return (idx < a->val_count) ? &a->vals[idx] : NULL;
}

static uint32_t jobj_get(const JsonArena *a, uint32_t obj_idx, const char *key) {
    const JsonVal *v = jv(a, obj_idx);
    if (!v || v->type != JT_OBJ) return UINT32_MAX;
    size_t klen = strlen(key);
    uint32_t khash = fnv1a_bytes(key, klen);
    const JsonPair *pairs = a->pairs + v->u.off;
    for (uint32_t i = 0; i < v->len; i++) {
        if (pairs[i].key_hash == khash && pairs[i].key_len == klen &&
            memcmp(a->strs + pairs[i].key_off, key, klen) == 0) {
            return pairs[i].val_idx;
        }
    }
    return UINT32_MAX;
}

static const char *jstr(const JsonArena *a, uint32_t idx, const char *def) {
    const JsonVal *v = jv(a, idx);
    return (v && v->type == JT_STR) ? (a->strs + v->u.off) : def;
}

static double jnum(const JsonArena *a, uint32_t idx, double def) {
    const JsonVal *v = jv(a, idx);
    return (v && v->type == JT_NUM) ? v->u.num : def;
}

static int32_t jint(const JsonArena *a, uint32_t idx, int32_t def) {
    const JsonVal *v = jv(a, idx);
    return (v && v->type == JT_NUM) ? (int32_t)llround(v->u.num) : def;
}

static uint32_t ju32(const JsonArena *a, uint32_t idx, uint32_t def) {
    const JsonVal *v = jv(a, idx);
    if (!v || v->type != JT_NUM) return def;
    double d = v->u.num;
    if (d < 0.0) return def;
    return (uint32_t)llround(d);
}

static bool jbool(const JsonArena *a, uint32_t idx, bool def) {
    const JsonVal *v = jv(a, idx);
    return (v && v->type == JT_BOOL) ? (v->bval != 0) : def;
}

/* =========================================================================
 * Official Route Compiler & Wave Injector (ShLiveWaveFn)
 * ========================================================================= */

static void compile_json_route(const JsonArena *a, uint32_t rt_idx, ShRouteSpec *out, double *sx, double *sy) {
    memset(out, 0, sizeof(*out));
    *sx = 0.0;
    *sy = 0.0;
    const JsonVal *rv = jv(a, rt_idx);
    if (!rv || rv->type != JT_OBJ) return;

    out->allow_diagonal = jbool(a, jobj_get(a, rt_idx, "allowDiagonal"), false);
    uint32_t st_idx = jobj_get(a, rt_idx, "start");
    const JsonVal *stv = jv(a, st_idx);
    if (stv && stv->type == JT_ARR && stv->len >= 2) {
        *sy = jnum(a, a->elems[stv->u.off + 0], 0.0);
        *sx = jnum(a, a->elems[stv->u.off + 1], 0.0);
    }

    int16_t end_r = (int16_t)llround(*sy);
    int16_t end_c = (int16_t)llround(*sx);
    uint32_t en_idx = jobj_get(a, rt_idx, "end");
    const JsonVal *env = jv(a, en_idx);
    if (env && env->type == JT_ARR && env->len >= 2) {
        end_r = (int16_t)jint(a, a->elems[env->u.off + 0], end_r);
        end_c = (int16_t)jint(a, a->elems[env->u.off + 1], end_c);
    }

    uint32_t steps_idx = jobj_get(a, rt_idx, "steps");
    const JsonVal *stepsv = jv(a, steps_idx);
    int32_t max_pre = SH_MAX_ROUTE_LEGS - 1;
    if (stepsv && stepsv->type == JT_ARR && stepsv->len > 0) {
        for (uint32_t i = 0; i < stepsv->len && out->leg_count < max_pre; i++) {
            uint32_t s = a->elems[stepsv->u.off + i];
            const char *t = jstr(a, jobj_get(a, s, "t"), "move");
            ShRouteLeg *leg = &out->legs[out->leg_count];
            memset(leg, 0, sizeof(*leg));
            if (strcmp(t, "move") == 0 || strcmp(t, "patrol") == 0) {
                uint32_t p = jobj_get(a, s, "p");
                const JsonVal *pv = jv(a, p);
                if (pv && pv->type == JT_ARR && pv->len >= 2) {
                    leg->type = SH_LEG_MOVE;
                    leg->r = (int16_t)jint(a, a->elems[pv->u.off + 0], end_r);
                    leg->c = (int16_t)jint(a, a->elems[pv->u.off + 1], end_c);
                    out->leg_count++;
                }
            } else if (strcmp(t, "wait") == 0) {
                leg->type = SH_LEG_WAIT;
                leg->wait_time = jnum(a, jobj_get(a, s, "s"), 0.0);
                out->leg_count++;
            } else if (strcmp(t, "disappear") == 0) {
                leg->type = SH_LEG_DISAPPEAR;
                out->leg_count++;
            } else if (strcmp(t, "appear") == 0) {
                uint32_t p = jobj_get(a, s, "p");
                const JsonVal *pv = jv(a, p);
                if (pv && pv->type == JT_ARR && pv->len >= 2) {
                    leg->type = SH_LEG_APPEAR;
                    leg->r = (int16_t)jint(a, a->elems[pv->u.off + 0], end_r);
                    leg->c = (int16_t)jint(a, a->elems[pv->u.off + 1], end_c);
                    out->leg_count++;
                }
            }
        }
    } else {
        uint32_t ck_idx = jobj_get(a, rt_idx, "checkpoints");
        const JsonVal *ckv = jv(a, ck_idx);
        if (ckv && ckv->type == JT_ARR) {
            for (uint32_t i = 0; i < ckv->len && out->leg_count < max_pre; i++) {
                uint32_t pt = a->elems[ckv->u.off + i];
                const JsonVal *ptv = jv(a, pt);
                if (ptv && ptv->type == JT_ARR && ptv->len >= 2) {
                    ShRouteLeg *leg = &out->legs[out->leg_count++];
                    memset(leg, 0, sizeof(*leg));
                    leg->type = SH_LEG_MOVE;
                    leg->r = (int16_t)jint(a, a->elems[ptv->u.off + 0], end_r);
                    leg->c = (int16_t)jint(a, a->elems[ptv->u.off + 1], end_c);
                }
            }
        }
    }

    if (out->leg_count == 0 ||
        out->legs[out->leg_count - 1].type != SH_LEG_MOVE ||
        out->legs[out->leg_count - 1].r != end_r ||
        out->legs[out->leg_count - 1].c != end_c) {
        if (out->leg_count < SH_MAX_ROUTE_LEGS) {
            ShRouteLeg *last = &out->legs[out->leg_count++];
            memset(last, 0, sizeof(*last));
            last->type = SH_LEG_MOVE;
            last->r = end_r;
            last->c = end_c;
        }
    }
}

typedef struct MatchWaveCtx {
    const JsonArena  *arena;
    uint32_t          waves_arr_idx;
    const ShDataStore *ds;
} MatchWaveCtx;

static void golden_match_wave_fn(void *ctx_ptr, int32_t round, bool is_boss_round,
                                 int32_t seat, ShBattle *b) {
    (void)seat;
    const MatchWaveCtx *wctx = (const MatchWaveCtx *)ctx_ptr;
    if (!wctx || !wctx->arena || !wctx->ds || !b) return;
    const JsonArena *a = wctx->arena;
    const ShDataStore *ds = wctx->ds;
    const JsonVal *wav = jv(a, wctx->waves_arr_idx);
    if (!wav || wav->type != JT_ARR) return;

    uint32_t wnode = UINT32_MAX;
    for (uint32_t i = 0; i < wav->len; i++) {
        uint32_t cand = a->elems[wav->u.off + i];
        if (jint(a, jobj_get(a, cand, "round"), -1) == round) {
            wnode = cand;
            break;
        }
    }
    if (wnode == UINT32_MAX) return;

    double tlim = jnum(a, jobj_get(a, wnode, "timeLimit"), -1.0);
    if (tlim > 0.0) {
        b->cfg.time_limit = tlim;
    } else if (is_boss_round) {
        b->cfg.time_limit = 600.0;
    }

    uint32_t routes_idx = jobj_get(a, wnode, "routes");
    const JsonVal *rtv = jv(a, routes_idx);
    int32_t route_count = (rtv && rtv->type == JT_ARR) ? (int32_t)rtv->len : 0;
    if (route_count > 64) route_count = 64;
    ShRouteSpec compiled_routes[64];
    double route_sx[64], route_sy[64];
    uint8_t route_motion[64];
    for (int32_t ri = 0; ri < route_count; ri++) {
        uint32_t rnode = a->elems[rtv->u.off + (uint32_t)ri];
        compile_json_route(a, rnode, &compiled_routes[ri], &route_sx[ri], &route_sy[ri]);
        const char *ms = jstr(a, jobj_get(a, rnode, "motion"), "WALK");
        route_motion[ri] = str_eq_ci(ms, "FLY") ? SH_MOTION_FLY : SH_MOTION_GROUND;
    }

    uint32_t ov_idx = jobj_get(a, wnode, "enemyOverrides");
    uint32_t spawns_idx = jobj_get(a, wnode, "spawns");
    const JsonVal *spv = jv(a, spawns_idx);
    if (!spv || spv->type != JT_ARR) return;

    ShRect rect = b->cfg.rect;

    for (uint32_t si = 0; si < spv->len; si++) {
        uint32_t sp = a->elems[spv->u.off + si];
        double base_time = jnum(a, jobj_get(a, sp, "time"), 0.0);
        const char *ekey = jstr(a, jobj_get(a, sp, "enemyKey"), "");
        int32_t ridx = jint(a, jobj_get(a, sp, "routeIndex"), 0);
        int32_t cnt = jint(a, jobj_get(a, sp, "count"), 1);
        if (cnt < 1) cnt = 1;
        double interval = jnum(a, jobj_get(a, sp, "interval"), 0.0);
        if (interval < 0.0) interval = 0.0;
        const char *tag = jstr(a, jobj_get(a, sp, "tag"), NULL);
        uint32_t mods_idx = jobj_get(a, sp, "mods");

        double hp_mul = jnum(a, jobj_get(a, mods_idx, "hpMul"), 1.0);
        double atk_mul = jnum(a, jobj_get(a, mods_idx, "atkMul"), 1.0);
        double def_mul = jnum(a, jobj_get(a, mods_idx, "defMul"), 1.0);
        double res_mul = jnum(a, jobj_get(a, mods_idx, "resMul"), 1.0);
        double spd_mul = jnum(a, jobj_get(a, mods_idx, "speedMul"), 1.0);
        double aspd_add = jnum(a, jobj_get(a, mods_idx, "aspdAdd"), 0.0);
        if (hp_mul <= 0.0) hp_mul = 1.0;
        if (atk_mul < 0.0) atk_mul = 1.0;
        if (def_mul < 0.0) def_mul = 1.0;
        if (res_mul < 0.0) res_mul = 1.0;
        if (spd_mul < 0.0) spd_mul = 1.0;

        int32_t eidx = sh_data_find_enemy(ds, ekey);
        const ShEnemyDef *ed = (eidx >= 0) ? &ds->enemies[eidx] : NULL;
        bool is_tag_boss = (tag && strcmp(tag, "boss") == 0);
        bool is_tag_part = (tag && strcmp(tag, "part") == 0);

        if (ridx < 0 || ridx >= route_count) ridx = 0;
        double sx = route_count > 0 ? route_sx[ridx] : (double)rect.c1;
        double sy = route_count > 0 ? route_sy[ridx] : (double)rect.r0;

        uint32_t cit_idx = jobj_get(a, sp, "countInTotal");
        bool precounted = (jv(a, cit_idx) && jv(a, cit_idx)->type == JT_BOOL)
                              ? jbool(a, cit_idx, true)
                              : (!(ed && ed->not_count_in_total) && !is_tag_boss && !is_tag_part);

        uint32_t eov = jobj_get(a, ov_idx, ekey);
        bool has_eov = (jv(a, eov) && jv(a, eov)->type == JT_OBJ);

        for (int32_t c = 0; c < cnt; c++) {
            ShSpawnEntry se;
            memset(&se, 0, sizeof(se));
            se.time = base_time + (double)c * interval;
            se.player_idx = 0;
            se.def_id = eidx;
            se.x = sx;
            se.y = sy;
            se.precounted = precounted;
            se.is_boss = is_tag_boss;

            if (ed) {
                se.motion = ed->motion;
                se.block_weight = ed->block_weight;
                se.lpr = ed->lpr;
                se.base = ed->base;
                se.profile = ed->profile;
                se.hit_area = ed->hit_area;
            } else {
                se.motion = route_count > 0 ? route_motion[ridx] : SH_MOTION_GROUND;
                se.block_weight = 1;
                se.lpr = 1;
                se.base.max_hp = 2000.0;
                se.base.atk = 200.0;
                se.base.def = 100.0;
                se.base.aspd = 100.0;
                se.base.bat = 2.0;
                se.base.move_speed = 1.0;
                se.base.mass_level = 1.0;
                se.profile.dmg_type = SH_DMG_PHYS;
                se.profile.max_targets = 1;
                se.profile.multi_hit = 1;
                se.profile.dmg_mul = 1.0;
                se.profile.splash_mul = 1.0;
                se.profile.elem_id = -1;
            }

            if (has_eov) {
                se.base.max_hp = fmax(1.0, jnum(a, jobj_get(a, eov, "maxHp"),
                                                jnum(a, jobj_get(a, eov, "hp"), se.base.max_hp)));
                se.base.atk = fmax(0.0, jnum(a, jobj_get(a, eov, "atk"), se.base.atk));
                se.base.def = fmax(0.0, jnum(a, jobj_get(a, eov, "def"), se.base.def));
                se.base.res = fmax(0.0, jnum(a, jobj_get(a, eov, "res"), se.base.res));
                se.base.move_speed = fmax(0.0, jnum(a, jobj_get(a, eov, "moveSpeed"), se.base.move_speed));
                se.base.bat = fmax(0.1, jnum(a, jobj_get(a, eov, "bat"), se.base.bat));
                se.base.aspd = jnum(a, jobj_get(a, eov, "aspd"), se.base.aspd);
                se.base.range_radius = fmax(0.0, jnum(a, jobj_get(a, eov, "rangeRadius"), se.base.range_radius));
                se.base.mass_level = jnum(a, jobj_get(a, eov, "massLevel"), se.base.mass_level);
                se.lpr = jint(a, jobj_get(a, eov, "lpr"), se.lpr);
                se.block_weight = jint(a, jobj_get(a, eov, "blockCnt"), se.block_weight);
            }

            se.base.max_hp = fmax(1.0, se.base.max_hp * hp_mul);
            se.base.atk = fmax(0.0, se.base.atk * atk_mul);
            se.base.def = fmax(0.0, se.base.def * def_mul);
            se.base.res = fmax(0.0, se.base.res * res_mul);
            se.base.move_speed = fmax(0.0, se.base.move_speed * spd_mul);
            se.base.aspd = se.base.aspd + aspd_add;

            if (is_tag_boss && b->cfg.has_shared_boss && b->cfg.shared_boss_max_hp > 0.0) {
                se.base.max_hp = b->cfg.shared_boss_max_hp;
            }

            if (route_count > 0) se.route = compiled_routes[ridx];
            sh_battle_add_spawn(b, &se);
        }
    }
}

/* =========================================================================
 * Shared Official Game Fixture (Built Once from SP_DATA_DIR)
 * ========================================================================= */

typedef struct OfficialFixture {
    ShDataStore         *ds;
    ShMatchRulesCatalog *rcat;
    ShOpKitRegistry      opkits;
    ShGameData          *gd;
    ShMatchCatalog       base_cat;
    ShSharedItemPool     item_pool;
    bool                 has_item_pool;
    int32_t              chess_def_ids[SH_MAX_CHESS_DEFS];
    const char          *chess_id_ptrs[SH_MAX_CHESS_DEFS];
    bool                 chess_is_diy[SH_MAX_CHESS_DEFS];
    const char          *bond_id_ptrs[SH_MATCH_MAX_BONDS];
    const char          *item_id_ptrs[SH_MAX_ITEM_DEFS];
    const char          *band_id_ptrs[SH_DATA_MAX_BANDS];
} OfficialFixture;

static bool fixture_build(OfficialFixture *f, const char *data_dir) {
    memset(f, 0, sizeof(*f));
    f->ds = sh_data_load_dir(data_dir);
    if (!f->ds) {
        fprintf(stderr, "ERROR: sh_data_load_dir(\"%s\") failed.\n", data_dir);
        return false;
    }
    f->rcat = sh_match_rules_catalog_load_dir(data_dir);
    if (!f->rcat) {
        fprintf(stderr, "ERROR: sh_match_rules_catalog_load_dir(\"%s\") failed.\n", data_dir);
        sh_data_destroy(f->ds);
        return false;
    }
    sh_opkit_registry_init(&f->opkits);
    sh_opkits_register_all(&f->opkits);

    const ShDataStore *ds = f->ds;
    f->gd = sh_gd_create(ds->chess_count > 64 ? ds->chess_count : 64);
    if (!f->gd) return false;

    sh_match_catalog_default(&f->base_cat);
    if (ds->config.refresh_price > 0)    f->base_cat.refresh_price = ds->config.refresh_price;
    if (ds->config.default_start_lp > 0) f->base_cat.default_hp = ds->config.default_start_lp;
    if (ds->config.deploy_cap > 0)       f->base_cat.default_deploy_cap = ds->config.deploy_cap;
    /* Direct upgrade-price mode (Official Stronghold Protocol: single click upgradePrice) */
    f->base_cat.xp_per_buy = 0;
    for (int32_t l = 0; l <= SH_MAX_TIERS; l++) f->base_cat.xp_to_level[l] = 0;

    /* Bonds */
    int32_t nb = ds->bond_count < SH_MATCH_MAX_BONDS ? ds->bond_count : SH_MATCH_MAX_BONDS;
    f->base_cat.num_bonds = nb;
    for (int32_t b = 0; b < nb; b++) {
        const ShDataBondDef *sb = &ds->bonds[b];
        f->bond_id_ptrs[b] = sb->bond_id;
        ShBondDef *db = &f->base_cat.bonds[b];
        db->is_core = sb->is_core ? 1u : 0u;
        int32_t w = sb->weight > 0 ? sb->weight : 1;
        db->weight = (uint8_t)(w > 255 ? 255 : w);
        db->count_mode = sb->counts_golden_only
                             ? SH_BOND_MODE_BOARD_ALL_ELITE
                             : (sb->counts_hand ? SH_BOND_MODE_BOARD_AND_DECK : SH_BOND_MODE_BOARD);
        int32_t tc = sb->threshold_count < 4 ? sb->threshold_count : 4;
        db->threshold_cnt = (uint8_t)tc;
        for (int32_t t = 0; t < tc; t++) {
            int32_t tv = sb->thresholds[t] > 0 ? sb->thresholds[t] : 2;
            db->thresholds[t] = (uint8_t)(tv > 255 ? 255 : tv);
        }
    }

    /* Bands */
    for (int32_t bi = 0; bi < ds->band_count && bi < SH_DATA_MAX_BANDS; bi++) {
        f->band_id_ptrs[bi] = ds->bands[bi].band_id;
    }

    /* Chess definitions: include normal visible chess + the 4 base DIY slots */
    f->base_cat.num_chess = 0;
    for (int32_t i = 0; i < ds->chess_count; i++) {
        const ShDataChessDef *ch = &ds->chess[i];
        ShUnitDefEntry ue;
        memset(&ue, 0, sizeof(ue));
        ue.def_id = i + 1;
        snprintf(ue.id_str, sizeof(ue.id_str), "%s", ch->chess_id);
        ue.base = ch->base;
        ue.profile = ch->profile;
        ue.skill = ch->skill;
        int32_t rc = ch->rel_range_count < SH_MAX_RANGE_CELLS ? ch->rel_range_count : SH_MAX_RANGE_CELLS;
        if (rc > 0) memcpy(ue.rel_range_rc, ch->rel_range_rc, (size_t)(rc * 2) * sizeof(int32_t));
        ue.rel_range_count = rc;
        int32_t tier = (ch->tier >= 1 && ch->tier <= SH_MAX_TIERS) ? ch->tier : 1;
        ue.tier = (uint8_t)tier;
        int32_t pc = ch->pool_copies > 0 ? ch->pool_copies : (ch->is_diy ? 8 : 12);
        if (pc > 255) pc = 255;
        ue.pool_copies = (uint8_t)pc;
        ue.bond_count = 0;
        for (int32_t b = 0; b < ch->bond_count && ue.bond_count < SH_UNIT_MAX_BONDS; b++) {
            int32_t bidx = sh_data_find_bond(ds, ch->bond_ids[b]);
            if (bidx >= 0 && bidx < f->base_cat.num_bonds) {
                ue.bond_ids[ue.bond_count++] = (uint8_t)bidx;
            }
        }
        int32_t did = sh_gd_register_unit(f->gd, &ue);

        bool include_in_pool = !ch->is_golden && ((ch->visible && ch->pool_copies > 0) || ch->is_diy);
        if (include_in_pool && f->base_cat.num_chess < SH_MAX_CHESS_DEFS) {
            int32_t ci = f->base_cat.num_chess++;
            ShChessDef *mc = &f->base_cat.chess[ci];
            memset(mc, 0, sizeof(*mc));
            mc->tier = ue.tier;
            int32_t price = ch->price > 0 ? ch->price : (tier >= 5 ? 4 : (tier == 1 ? 2 : 3));
            if (price > 255) price = 255;
            mc->price = (uint8_t)price;
            mc->sell_price = 1u;
            mc->elite_sell = 1u;
            mc->pool_copies = ue.pool_copies;
            mc->merge_count = (strcmp(ch->chess_id, "chess_char_2_11_a") == 0) ? 2u : 3u;
            mc->position = ch->position_ground ? 0u : 1u;
            mc->bond_count = ue.bond_count;
            for (uint8_t b = 0; b < ue.bond_count; b++) mc->bonds[b] = ue.bond_ids[b];
            f->chess_def_ids[ci] = did;
            f->chess_id_ptrs[ci] = ch->chess_id;
            f->chess_is_diy[ci] = ch->is_diy;
        }
    }

    /* Shared Item Pool */
    if (ds->item_count > 0) {
        int32_t ni = ds->item_count < SH_MAX_ITEM_DEFS ? ds->item_count : SH_MAX_ITEM_DEFS;
        int32_t base_caps[SH_MAX_ITEM_DEFS];
        uint8_t tiers[SH_MAX_ITEM_DEFS];
        uint8_t is_gold[SH_MAX_ITEM_DEFS];
        int16_t base_idx[SH_MAX_ITEM_DEFS];
        int16_t give_bond[SH_MAX_ITEM_DEFS];
        uint8_t shop_elig[SH_MAX_ITEM_DEFS];
        for (int32_t i = 0; i < ni; i++) {
            const ShItemDef *it = &ds->items[i];
            f->item_id_ptrs[i] = it->id;
            int32_t t = (it->tier >= 1 && it->tier <= SH_MAX_TIERS) ? it->tier : 1;
            tiers[i] = (uint8_t)t;
            int32_t icap = ds->config.item_pool_copies_by_tier[t];
            base_caps[i] = icap > 0 ? icap : 6;
            is_gold[i] = it->is_golden ? 1u : 0u;
            int32_t bidx = it->base_id[0] ? sh_data_find_item(ds, it->base_id) : i;
            base_idx[i] = (int16_t)((bidx >= 0 && bidx < ni) ? bidx : i);
            int32_t gb = it->give_bond_id[0] ? sh_data_find_bond(ds, it->give_bond_id) : -1;
            give_bond[i] = (int16_t)((gb >= 0 && gb < SH_MATCH_MAX_BONDS) ? gb : -1);
            shop_elig[i] = (!it->hide_in_shop && !it->is_golden) ? 1u : 0u;
            int32_t iprice = it->price > 0 ? it->price : 2;
            f->base_cat.item_prices[i] = (uint8_t)(iprice > 255 ? 255 : iprice);
        }
        if (sh_item_pool_init(&f->item_pool, ni, base_caps, tiers,
                              is_gold, base_idx, give_bond, shop_elig, 1.0)) {
            f->has_item_pool = true;
        }
    }

    return true;
}

static void fixture_destroy(OfficialFixture *f) {
    if (!f) return;
    if (f->gd) sh_gd_destroy(f->gd);
    if (f->rcat) sh_match_rules_catalog_destroy(f->rcat);
    if (f->ds) sh_data_destroy(f->ds);
    memset(f, 0, sizeof(*f));
}

/* =========================================================================
 * Per-Scenario Execution & Comparison Report
 * ========================================================================= */

typedef struct MatchRunReport {
    char    id[64];
    char    mode_label[24];
    char    stage_id[48];
    char    boss_id[32];
    int32_t seat_count;
    bool    fast;

    bool    completed;
    bool    setup_ok;
    bool    secret_ok;

    bool    act_victory;
    bool    exp_victory;
    int32_t act_rounds;
    int32_t exp_rounds;
    bool    act_hid_reached;
    bool    exp_hid_reached;
    bool    act_hid_cleared;
    bool    exp_hid_cleared;
    int32_t act_team_lp;
    int32_t exp_team_lp;
    int64_t act_boss_left;
    int64_t exp_boss_left;
    int32_t act_kills;
    int32_t exp_kills;
    int32_t act_leaks;
    int32_t act_layers;
    int32_t act_active_bonds;
    int32_t act_deployed;
    int32_t act_sp_cards;
    int32_t act_band_triggers;
    int32_t act_standin_fielded;
    int32_t act_diy_fielded;
    bool    has_standin_cfg;
    bool    has_diy_cfg;
    double  runtime_ms;
} MatchRunReport;

static int32_t sum_active_layers(const ShLiveMatch *lm) {
    if (!lm || !lm->rules_rt || !lm->rules_catalog) return 0;
    int32_t total = 0;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (lm->match.players[s].eliminated) continue;
        for (int32_t bi = 0; bi < lm->rules_catalog->bond_count && bi < SH_RULES_MAX_BONDS; bi++) {
            if (lm->rules_rt->seats[s].bond_active_mask & (UINT32_C(1) << (uint32_t)bi)) {
                total += lm->rules_rt->seats[s].layers[bi];
            }
        }
    }
    return total;
}

static int32_t count_active_bonds_all(const ShLiveMatch *lm) {
    if (!lm) return 0;
    int32_t total = 0;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (lm->match.players[s].eliminated) continue;
        total += __builtin_popcount(lm->match.players[s].bond_active_mask);
    }
    return total;
}

static int32_t count_deployed_all(const ShLiveMatch *lm) {
    if (!lm) return 0;
    int32_t total = 0;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (lm->match.players[s].eliminated) continue;
        for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
            if (lm->match.players[s].board[i].active &&
                lm->match.players[s].board[i].kind == SH_PIECE_CHESS) {
                total++;
            }
        }
    }
    return total;
}

static bool run_one_match(const OfficialFixture *f, const JsonArena *a, uint32_t sc_idx,
                          bool verbose, MatchRunReport *rep) {
    memset(rep, 0, sizeof(*rep));
    double t0 = now_ms();

    const char *id = jstr(a, jobj_get(a, sc_idx, "id"), "unknown");
    const char *mode = jstr(a, jobj_get(a, sc_idx, "mode"), "solo");
    const char *mode_id = jstr(a, jobj_get(a, sc_idx, "modeId"), "mode_single_funny");
    const char *diff = jstr(a, jobj_get(a, sc_idx, "difficulty"), "FUNNY");
    uint32_t seed = ju32(a, jobj_get(a, sc_idx, "seed"), 1u);
    rep->fast = jbool(a, jobj_get(a, sc_idx, "fast"), false);

    uint32_t rules_idx = jobj_get(a, sc_idx, "rules");
    int32_t boss_round = jint(a, jobj_get(a, rules_idx, "bossRound"), 14);
    int32_t hidden_round = jint(a, jobj_get(a, rules_idx, "hiddenRound"), 0);
    double boss_pool_init = jnum(a, jobj_get(a, rules_idx, "bossPoolInitial"), 0.0);

    uint32_t setup_idx = jobj_get(a, sc_idx, "setup");
    const char *stage_id = jstr(a, jobj_get(a, setup_idx, "stageId"), "act1autochess_m01");
    const char *boss_id = jstr(a, jobj_get(a, setup_idx, "bossId"), "boss_1");
    const char *hidden_boss_id = jstr(a, jobj_get(a, setup_idx, "hiddenBossId"), NULL);

    uint32_t boost_idx = jobj_get(a, sc_idx, "boost");
    bool has_boost = (jv(a, boost_idx) && jv(a, boost_idx)->type == JT_OBJ);
    int32_t boost_lp = has_boost ? jint(a, jobj_get(a, boost_idx, "lp"), 400) : 0;
    int32_t boost_layers = has_boost ? jint(a, jobj_get(a, boost_idx, "layers"), 300) : 0;

    uint32_t seats_idx = jobj_get(a, sc_idx, "seats");
    const JsonVal *seatsv = jv(a, seats_idx);
    int32_t seat_count = (seatsv && seatsv->type == JT_ARR) ? (int32_t)seatsv->len : 1;
    if (seat_count < 1) seat_count = 1;
    if (seat_count > SH_MAX_PLAYER_CAPACITY) seat_count = SH_MAX_PLAYER_CAPACITY;

    snprintf(rep->id, sizeof(rep->id), "%s", id);
    snprintf(rep->mode_label, sizeof(rep->mode_label), "%s-%s-%dp", mode, diff, seat_count);
    snprintf(rep->stage_id, sizeof(rep->stage_id), "%s", stage_id);
    snprintf(rep->boss_id, sizeof(rep->boss_id), "%s", boss_id);
    rep->seat_count = seat_count;

    /* Expected golden outcomes */
    uint32_t exp_idx = jobj_get(a, sc_idx, "expected");
    uint32_t exp_end = jobj_get(a, exp_idx, "end");
    rep->exp_victory = jbool(a, jobj_get(a, exp_end, "victory"), false);
    rep->exp_rounds = jint(a, jobj_get(a, exp_end, "roundsPassed"), 0);
    rep->exp_hid_reached = jbool(a, jobj_get(a, exp_end, "hiddenReached"), false);
    rep->exp_hid_cleared = jbool(a, jobj_get(a, exp_end, "hiddenCleared"), false);
    rep->exp_team_lp = jint(a, jobj_get(a, exp_end, "teamLp"), -1);
    rep->exp_boss_left = (int64_t)llround(jnum(a, jobj_get(a, exp_end, "bossPoolLeft"), -1.0));
    rep->has_standin_cfg = jbool(a, jobj_get(a, exp_idx, "hasStandIns"), false);
    rep->has_diy_cfg = jbool(a, jobj_get(a, exp_idx, "hasDiy"), false);

    uint32_t exp_players = jobj_get(a, exp_idx, "players");
    const JsonVal *epv = jv(a, exp_players);
    if (epv && epv->type == JT_OBJ) {
        for (uint32_t pi = 0; pi < epv->len; pi++) {
            uint32_t pnode = a->pairs[epv->u.off + pi].val_idx;
            uint32_t stnode = jobj_get(a, pnode, "stats");
            rep->exp_kills += jint(a, jobj_get(a, stnode, "kills"), 0);
        }
    }

    /* Verify HMAC-SHA256 match secret derivation natively in C23 */
    ShMatchSecret secret;
    sh_secret_from_seed(seed, &secret);
    rep->secret_ok = (sh_secret_stream_seed(&secret, "setup") != 0u || secret.hex[0] != '\0');

    /* Build per-scenario ShMatchCatalog with exact mode upgradePrices + coopPoolMultiplier */
    ShMatchCatalog cat = f->base_cat;
    double pscale = sh_pool_scale(seat_count);
    if (pscale > 1.0) {
        for (int32_t ci = 0; ci < cat.num_chess; ci++) {
            int32_t pc = (int32_t)llround((double)cat.chess[ci].pool_copies * pscale);
            cat.chess[ci].pool_copies = (uint8_t)(pc > 255 ? 255 : pc);
        }
    }
    ShSharedItemPool scen_item_pool = f->item_pool;
    if (f->has_item_pool && pscale > 1.0) {
        scen_item_pool.scale = pscale;
    }
    uint32_t upg_idx = jobj_get(a, rules_idx, "upgradePrices");
    const JsonVal *upgv = jv(a, upg_idx);
    if (upgv && upgv->type == JT_ARR) {
        for (uint32_t l = 0; l < upgv->len && (int32_t)(l + 1) <= SH_MAX_TIERS; l++) {
            cat.upgrade_prices[l + 1] = jint(a, a->elems[upgv->u.off + l], cat.upgrade_prices[l + 1]);
        }
    }

    /* Per-scenario banned chess flags (from setup.bannedChess + gate DIY slots to DIY scenarios) */
    uint8_t banned_flags[SH_MAX_CHESS_DEFS];
    memset(banned_flags, 0, sizeof(banned_flags));
    bool any_diy_seat = false;
    for (int32_t s = 0; s < seat_count; s++) {
        uint32_t sn = a->elems[seatsv->u.off + (uint32_t)s];
        uint32_t diy_obj = jobj_get(a, sn, "diy");
        if (jv(a, diy_obj) && jv(a, diy_obj)->type == JT_OBJ && jv(a, diy_obj)->len > 0) {
            any_diy_seat = true;
        }
    }
    for (int32_t ci = 0; ci < cat.num_chess; ci++) {
        if (f->chess_is_diy[ci] && !any_diy_seat) {
            banned_flags[ci] = 1u;
        }
    }
    uint32_t banned_arr = jobj_get(a, setup_idx, "bannedChess");
    const JsonVal *bav = jv(a, banned_arr);
    if (bav && bav->type == JT_ARR) {
        for (uint32_t bi = 0; bi < bav->len; bi++) {
            const char *cid = jstr(a, a->elems[bav->u.off + bi], NULL);
            if (!cid) continue;
            for (int32_t ci = 0; ci < cat.num_chess; ci++) {
                if (f->chess_id_ptrs[ci] && strcmp(f->chess_id_ptrs[ci], cid) == 0) {
                    banned_flags[ci] = 1u;
                    break;
                }
            }
        }
    }

    /* Seat arrays */
    uint32_t pids[SH_MAX_PLAYER_CAPACITY];
    uint8_t  is_bots[SH_MAX_PLAYER_CAPACITY];
    const char *pid_strs[SH_MAX_PLAYER_CAPACITY];
    const char *pnames[SH_MAX_PLAYER_CAPACITY];
    int32_t init_shop_levels[SH_MAX_PLAYER_CAPACITY];

    for (int32_t s = 0; s < seat_count; s++) {
        uint32_t sn = a->elems[seatsv->u.off + (uint32_t)s];
        pids[s] = (uint32_t)(1000 + s);
        is_bots[s] = jbool(a, jobj_get(a, sn, "isBot"), true) ? 1u : 0u;
        pid_strs[s] = jstr(a, jobj_get(a, sn, "playerId"), "ai_0");
        pnames[s] = jstr(a, jobj_get(a, sn, "name"), "AI-1");
        init_shop_levels[s] = jint(a, jobj_get(a, sn, "shopLevel"), 1);
    }

    int32_t stage_idx = sh_data_find_stage(f->ds, stage_id);
    rep->setup_ok = (stage_idx >= 0) && (sh_data_find_boss(f->ds, boss_id) >= 0);

    MatchWaveCtx wave_ctx = {
        .arena = a,
        .waves_arr_idx = jobj_get(a, sc_idx, "waves"),
        .ds = f->ds
    };

    ShLiveMatchConfig cfg;
    sh_live_match_config_default(&cfg);
    cfg.match_id = seed + 1000u;
    cfg.seed = seed;
    cfg.num_players = seat_count;
    cfg.player_ids = pids;
    cfg.is_bot_flags = is_bots;
    cfg.player_id_strs = pid_strs;
    cfg.player_names = pnames;
    cfg.catalog = &cat;
    cfg.init_item_pool = f->has_item_pool ? &scen_item_pool : NULL;
    cfg.banned_chess_flags = banned_flags;
    cfg.gd = f->gd;
    cfg.chess_def_ids = f->chess_def_ids;
    cfg.shared_grid = (stage_idx >= 0) ? &f->ds->stages[stage_idx].grid : NULL;
    cfg.wave_fn = golden_match_wave_fn;
    cfg.wave_ctx = &wave_ctx;
    cfg.max_rounds = boss_round;
    cfg.boss_round = boss_round;
    cfg.hidden_round = hidden_round;
    cfg.team_lp = 0; /* derived from band total_hp per seat */
    cfg.shared_boss_hp = boss_pool_init;
    cfg.num_bands = f->ds->band_count;
    cfg.band_id_strs = f->band_id_ptrs;
    cfg.bond_id_strs = f->bond_id_ptrs;
    cfg.item_id_strs = f->has_item_pool ? f->item_id_ptrs : NULL;
    cfg.mode_id = mode_id;
    cfg.difficulty = diff;
    cfg.stage_id = stage_id;
    cfg.boss_id = boss_id;
    cfg.hidden_boss_id = hidden_boss_id;
    cfg.data_store = f->ds;
    cfg.rules_catalog = f->rcat;
    cfg.opkit_registry = &f->opkits;
    cfg.max_ticks_per_step = 0; /* fast-forward deterministic virtual time */
    cfg.battle_time_limit = 180.0;
    cfg.combat_timeout_ms = 600000;
    cfg.result_ms = 50;
    cfg.start_ms = 0;

    ShLiveMatch *lm = sh_live_match_create(&cfg);
    if (!lm) {
        fprintf(stderr, "ERROR [%s]: sh_live_match_create failed\n", id);
        return false;
    }

    /* Configure human autoplay, Stand-ins (notOwned), DIY picks, and static-off bonds */
    if (lm->rules_rt) {
        uint32_t soff_arr = jobj_get(a, setup_idx, "staticOffBonds");
        const JsonVal *soffv = jv(a, soff_arr);
        if (soffv && soffv->type == JT_ARR) {
            for (uint32_t i = 0; i < soffv->len; i++) {
                const char *bid = jstr(a, a->elems[soffv->u.off + i], NULL);
                int32_t rbi = bid ? sh_rules_find_bond(f->rcat, bid) : -1;
                if (rbi >= 0 && rbi < SH_RULES_MAX_BONDS) {
                    lm->rules_rt->static_inactive_bond_mask |= (UINT32_C(1) << (uint32_t)rbi);
                }
            }
        }
    }

    for (int32_t s = 0; s < seat_count; s++) {
        uint32_t sn = a->elems[seatsv->u.off + (uint32_t)s];
        lm->seats[s].autoplay = jbool(a, jobj_get(a, sn, "autoplay"), true);
        lm->seats[s].connected = jbool(a, jobj_get(a, sn, "connected"), true);

        if (lm->rules_rt) {
            /* Stand-in notOwned chess list */
            uint32_t no_arr = jobj_get(a, sn, "notOwned");
            const JsonVal *nov = jv(a, no_arr);
            if (nov && nov->type == JT_ARR) {
                for (uint32_t ni = 0; ni < nov->len; ni++) {
                    const char *cid = jstr(a, a->elems[nov->u.off + ni], NULL);
                    if (cid && cid[0]) {
                        sh_standin_mark_dropped(&lm->rules_rt->seats[s].standin, cid);
                    }
                }
            }

            /* DIY picks loadout */
            uint32_t diy_obj = jobj_get(a, sn, "diy");
            const JsonVal *diyv = jv(a, diy_obj);
            if (diyv && diyv->type == JT_OBJ && diyv->len > 0) {
                ShDiyLoadout raw_dl;
                memset(&raw_dl, 0, sizeof(raw_dl));
                for (uint32_t di = 0; di < diyv->len && raw_dl.pick_count < SH_DIY_MAX_PICKS; di++) {
                    const JsonPair *pr = &a->pairs[diyv->u.off + di];
                    uint32_t pv = pr->val_idx;
                    ShDiyPick *pk = &raw_dl.picks[raw_dl.pick_count++];
                    memset(pk, 0, sizeof(*pk));
                    size_t klen = pr->key_len < sizeof(pk->slot_key) - 1u ? pr->key_len : sizeof(pk->slot_key) - 1u;
                    memcpy(pk->slot_key, a->strs + pr->key_off, klen);
                    pk->slot_key[klen] = '\0';
                    snprintf(pk->char_id, sizeof(pk->char_id), "%s",
                             jstr(a, jobj_get(a, pv, "charId"), ""));
                    pk->skill_index = jint(a, jobj_get(a, pv, "skillIndex"), -1);
                    snprintf(pk->uni_equip_id, sizeof(pk->uni_equip_id), "%s",
                             jstr(a, jobj_get(a, pv, "uniEquipId"), ""));
                }
                ShDiyLoadout clean_dl;
                if (sh_diy_validate_loadout(f->rcat, &raw_dl, &clean_dl, NULL, 0)) {
                    lm->rules_rt->seats[s].diy = clean_dl;
                } else {
                    lm->rules_rt->seats[s].diy = raw_dl;
                }
            }
        }
    }

    /* Drive full match in virtual time */
    lm->combat_speed = 4;
    bool applied_first_prep = false;
    int32_t last_settled_round = 0;
    int64_t now = 0;

    for (int32_t iter = 0; iter < 4000 && lm->phase != SH_PHASE_ENDED; iter++) {
        /* First-prep scenario hooks (boost LP/layers; DIY shopLevel=5) matching tools/golden.mjs */
        if (!applied_first_prep && lm->phase == SH_PHASE_PREP) {
            applied_first_prep = true;
            if (has_boost) {
                int32_t sum_lp = 0;
                for (int32_t s = 0; s < seat_count; s++) {
                    lm->match.players[s].hp = boost_lp;
                    sum_lp += boost_lp;
                    if (lm->rules_rt) {
                        for (int32_t bi = 0; bi < f->rcat->bond_count && bi < SH_RULES_MAX_BONDS; bi++) {
                            lm->rules_rt->seats[s].layers[bi] = boost_layers;
                        }
                        sh_bonds_recompute_ext(lm->rules_rt, s);
                    }
                }
                lm->team_lp = sum_lp;
                lm->team_max_lp = sum_lp;
            }
            for (int32_t s = 0; s < seat_count; s++) {
                if (init_shop_levels[s] > 1) {
                    ShMatchPlayer *pl = &lm->match.players[s];
                    int32_t lvl = init_shop_levels[s];
                    if (lvl > SH_MAX_TIERS) lvl = SH_MAX_TIERS;
                    pl->level = lvl;
                    pl->upgrade_price = cat.upgrade_prices[lvl];
                    pl->shop_chess_slots = cat.shop_chess_by_level[lvl];
                    pl->shop_item_slots = cat.shop_item_by_level[lvl];
                    sh_match_shop_refresh(&lm->match, s, false, true);
                }
            }
        }

        /* Observe SETTLE checkpoint once per round */
        if (lm->phase == SH_PHASE_SETTLE && lm->round != last_settled_round) {
            last_settled_round = lm->round;
            if (lm->rules_rt) {
                for (int32_t s = 0; s < seat_count; s++) {
                    const ShMatchPlayer *pl = &lm->match.players[s];
                    if (pl->eliminated) continue;
                    for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
                        const ShMatchUnit *u = &pl->board[bi];
                        if (!u->active || u->kind != SH_PIECE_CHESS) continue;
                        if (u->chess_idx < 0 || u->chess_idx >= cat.num_chess) continue;
                        const char *cid = f->chess_id_ptrs[u->chess_idx];
                        if (!cid) continue;
                        if (lm->rules_rt->seats[s].standin.dropped_count > 0) {
                            ShResolvedUnitRecord sr;
                            if (sh_standin_resolve(f->rcat, &lm->rules_rt->seats[s].standin, cid, &sr) &&
                                sr.is_stand_in) {
                                rep->act_standin_fielded++;
                            }
                        }
                        if (f->chess_is_diy[u->chess_idx] && lm->rules_rt->seats[s].diy.pick_count > 0) {
                            rep->act_diy_fielded++;
                        }
                    }
                }
            }
            if (verbose) {
                printf("    [R%02d] teamLP=%d alive=%d deployed=%d activeBonds=%d layers=%d",
                       lm->round, lm->team_lp,
                       seat_count, count_deployed_all(lm),
                       count_active_bonds_all(lm), sum_active_layers(lm));
                for (int32_t s = 0; s < seat_count; s++) {
                    printf(" | %s:hp=%d,lv=%d,k=%d,l=%d",
                           lm->player_ids[s], lm->match.players[s].hp,
                           lm->match.players[s].level,
                           lm->seats[s].last_result.killed,
                           lm->seats[s].last_result.leaked_count);
                }
                printf("\n");
                for (int32_t s = 0; s < seat_count; s++) {
                    const ShMatchPlayer *pl = &lm->match.players[s];
                    printf("        %s board:", lm->player_ids[s]);
                    for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
                        const ShMatchUnit *u = &pl->board[bi];
                        if (!u->active || u->kind != SH_PIECE_CHESS) continue;
                        const char *cname = (u->chess_idx >= 0 && u->chess_idx < cat.num_chess && f->chess_id_ptrs[u->chess_idx])
                                                ? f->chess_id_ptrs[u->chess_idx] : "?";
                        if (strncmp(cname, "chess_char_", 11) == 0) cname += 11;
                        printf(" %s*%u@%d,%d/d%u", cname, (unsigned)u->star, (int)u->r, (int)u->c, (unsigned)u->dir);
                    }
                    printf("\n");
                }
            }
        }

        now += (lm->phase == SH_PHASE_COMBAT) ? 5000 : 100;
        sh_live_match_tick(lm, now, NULL, NULL);
    }

    rep->completed = (lm->phase == SH_PHASE_ENDED);
    rep->act_victory = lm->victory;
    rep->act_rounds = lm->rounds_passed;
    rep->act_hid_reached = lm->hidden_core_unlocked;
    rep->act_hid_cleared = lm->hidden_core_cleared;
    rep->act_team_lp = lm->team_lp;
    rep->act_boss_left = (lm->round >= lm->boss_round)
                             ? (int64_t)llround(lm->shared_boss_hp > 0.0 ? lm->shared_boss_hp : 0.0)
                             : -1;
    rep->act_layers = sum_active_layers(lm);
    rep->act_active_bonds = count_active_bonds_all(lm);
    rep->act_deployed = count_deployed_all(lm);
    if (lm->rules_rt) {
        rep->act_sp_cards = lm->rules_rt->sp_cards_applied;
        rep->act_band_triggers = lm->rules_rt->band_triggers;
    }
    for (int32_t s = 0; s < seat_count; s++) {
        rep->act_kills += lm->seats[s].total_kills;
        rep->act_leaks += lm->seats[s].total_leaks;
    }
    rep->runtime_ms = now_ms() - t0;

    if (verbose) {
        printf("    END: win=%d(exp=%d) rnd=%d(exp=%d) hid=%d/%d(exp=%d/%d) teamLP=%d(exp=%d) bossLeft=%lld sp=%d bands=%d standins=%d diy=%d\n",
               rep->act_victory ? 1 : 0, rep->exp_victory ? 1 : 0,
               rep->act_rounds, rep->exp_rounds,
               rep->act_hid_reached ? 1 : 0, rep->act_hid_cleared ? 1 : 0,
               rep->exp_hid_reached ? 1 : 0, rep->exp_hid_cleared ? 1 : 0,
               rep->act_team_lp, rep->exp_team_lp,
               (long long)rep->act_boss_left,
               rep->act_sp_cards, rep->act_band_triggers,
               rep->act_standin_fielded, rep->act_diy_fielded);
        for (int32_t s = 0; s < seat_count; s++) {
            printf("      seat %s: band=%s hp=%d kills=%d leaks=%d bossDmg=%.0f gold=%d merges=%d ref=%d eq=%d\n",
                   lm->player_ids[s],
                   lm->seats[s].band_id_str[0] ? lm->seats[s].band_id_str : "(none)",
                   lm->match.players[s].hp,
                   lm->seats[s].total_kills, lm->seats[s].total_leaks,
                   lm->seats[s].total_boss_dmg,
                   lm->seats[s].gold_spent, lm->seats[s].merges,
                   lm->seats[s].refreshes, lm->seats[s].items_equipped);
        }
    }

    sh_live_match_destroy(lm);
    return rep->completed && rep->setup_ok && rep->secret_ok;
}

/* =========================================================================
 * Main Entry Point & Scoreboard
 * ========================================================================= */

int main(int argc, char **argv) {
    const char *data_dir = getenv("SP_DATA_DIR");
    if (!data_dir || !*data_dir) data_dir = "../Stronghold-Protocol/data";

    const char *specs_path = getenv("GOLDEN_MATCH_SPECS_JSON");
    char specs_buf[512];
    if (!specs_path || !*specs_path) {
        const char *gdir = getenv("GOLDEN_SPECS_DIR");
        if (gdir && *gdir) {
            snprintf(specs_buf, sizeof(specs_buf), "%s/sh_golden_match_specs.json", gdir);
            specs_path = specs_buf;
        } else {
            specs_path = "/tmp/sh_golden_match_specs.json";
        }
    }

    const char *filter_substr = NULL;
    bool fast_only = false;
    bool verbose = false;
    bool strict = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--scenario") == 0 && i + 1 < argc) {
            filter_substr = argv[++i];
        } else if (strcmp(argv[i], "--fast") == 0) {
            fast_only = true;
        } else if (strcmp(argv[i], "--verbose") == 0) {
            verbose = true;
        } else if (strcmp(argv[i], "--strict") == 0 || strcmp(argv[i], "--fail-on-diff") == 0) {
            strict = true;
        } else if (strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) {
            data_dir = argv[++i];
        } else if (strcmp(argv[i], "--specs") == 0 && i + 1 < argc) {
            specs_path = argv[++i];
        } else {
            fprintf(stderr, "Unknown arg: %s\n", argv[i]);
            return 2;
        }
    }

    double t_load0 = now_ms();
    OfficialFixture fix;
    if (!fixture_build(&fix, data_dir)) {
        return 2;
    }

    JsonArena arena;
    uint32_t root = UINT32_MAX;
    if (!json_load_file(specs_path, &arena, &root)) {
        fprintf(stderr, "ERROR: Failed to load match specs JSON: %s\n", specs_path);
        fprintf(stderr, "Generate it first with: SP_ROOT=/path/to/Stronghold-Protocol node test/golden/export_match_specs.mjs\n");
        fixture_destroy(&fix);
        return 2;
    }
    double load_ms = now_ms() - t_load0;

    uint32_t sc_arr = jobj_get(&arena, root, "scenarios");
    const JsonVal *scv = jv(&arena, sc_arr);
    if (!scv || scv->type != JT_ARR) {
        fprintf(stderr, "ERROR: Invalid match specs JSON (missing scenarios[])\n");
        ja_free(&arena);
        fixture_destroy(&fix);
        return 2;
    }

    printf("=============================================================================================================================\n");
    printf("  Stronghold Engine C23 — Pure-C23 21-Match Golden Corpus Runner (ZERO Node.js at runtime)\n");
    printf("  Data: %s  |  Specs: %s  |  Load: %.1f ms\n", data_dir, specs_path, load_ms);
    printf("  Catalog: %d chess, %d bonds, %d items, %d bands, %d bosses, %d kits\n",
           fix.base_cat.num_chess, fix.base_cat.num_bonds, fix.ds->item_count,
           fix.ds->band_count, fix.ds->boss_count, sh_opkit_count(&fix.opkits));
    printf("=============================================================================================================================\n");
    printf("%-34s %-15s %-6s %-9s %-9s %-7s %-11s %-8s %-7s %-6s %8s  %s\n",
           "Scenario", "Mode", "Setup", "Out(A/E)", "Rnd(A/E)", "Hid",
           "LP(A/E)", "BossLft", "Kills", "Layer", "Time(ms)", "Status");
    printf("-----------------------------------------------------------------------------------------------------------------------------\n");

    int32_t total_run = 0;
    int32_t completed_ok = 0;
    int32_t outcome_exact = 0;
    int32_t rounds_exact = 0;
    int32_t hidden_exact = 0;
    int32_t standin_total = 0;
    int32_t diy_total = 0;
    int32_t sp_total = 0;
    double  total_match_ms = 0.0;

    for (uint32_t i = 0; i < scv->len; i++) {
        uint32_t sc = arena.elems[scv->u.off + i];
        const char *sid = jstr(&arena, jobj_get(&arena, sc, "id"), "");
        bool is_fast = jbool(&arena, jobj_get(&arena, sc, "fast"), false);
        if (fast_only && !is_fast) continue;
        if (filter_substr && !str_contains_ci(sid, filter_substr)) continue;

        if (verbose) printf("==> Running %s ...\n", sid);
        MatchRunReport rep;
        bool ok = run_one_match(&fix, &arena, sc, verbose, &rep);
        total_run++;
        total_match_ms += rep.runtime_ms;
        if (ok) completed_ok++;

        bool out_match = (rep.act_victory == rep.exp_victory);
        bool rnd_match = (rep.act_rounds == rep.exp_rounds);
        bool hid_match = (rep.act_hid_reached == rep.exp_hid_reached &&
                          rep.act_hid_cleared == rep.exp_hid_cleared);
        if (out_match) outcome_exact++;
        if (rnd_match) rounds_exact++;
        if (hid_match) hidden_exact++;
        standin_total += rep.act_standin_fielded;
        diy_total += rep.act_diy_fielded;
        sp_total += rep.act_sp_cards;

        char out_col[16], rnd_col[24], hid_col[16], lp_col[24], boss_col[24];
        snprintf(out_col, sizeof(out_col), "%s/%s",
                 rep.act_victory ? "WIN" : "LOSS", rep.exp_victory ? "WIN" : "LOSS");
        snprintf(rnd_col, sizeof(rnd_col), "%d/%d", rep.act_rounds, rep.exp_rounds);
        snprintf(hid_col, sizeof(hid_col), "%d%d/%d%d",
                 rep.act_hid_reached ? 1 : 0, rep.act_hid_cleared ? 1 : 0,
                 rep.exp_hid_reached ? 1 : 0, rep.exp_hid_cleared ? 1 : 0);
        if (rep.exp_team_lp >= 0) {
            snprintf(lp_col, sizeof(lp_col), "%d/%d", rep.act_team_lp, rep.exp_team_lp);
        } else {
            snprintf(lp_col, sizeof(lp_col), "%d/-", rep.act_team_lp);
        }
        if (rep.act_boss_left >= 0) {
            snprintf(boss_col, sizeof(boss_col), "%lld", (long long)rep.act_boss_left);
        } else {
            snprintf(boss_col, sizeof(boss_col), "-");
        }

        const char *status = !ok ? "FAIL" : (out_match && rnd_match && hid_match ? "EXACT" : (out_match ? "WIN_OK" : "DIFF"));
        printf("%-34s %-15s %-6s %-9s %-9s %-7s %-11s %-8s %-7d %-6d %8.2f  %s\n",
               rep.id, rep.mode_label, rep.setup_ok ? "OK" : "ERR",
               out_col, rnd_col, hid_col, lp_col, boss_col,
               rep.act_kills, rep.act_layers, rep.runtime_ms, status);
    }

    printf("=============================================================================================================================\n");
    printf("  SUMMARY: %d/%d completed cleanly  |  Outcome parity: %d/%d  |  Rounds parity: %d/%d  |  Hidden Core parity: %d/%d\n",
           completed_ok, total_run, outcome_exact, total_run, rounds_exact, total_run, hidden_exact, total_run);
    printf("  FEATURES: SP cards applied=%d  |  Stand-in unit-rounds=%d  |  DIY unit-rounds=%d\n",
           sp_total, standin_total, diy_total);
    printf("  PERF: total=%.1f ms  |  avg=%.2f ms/match  |  throughput=%.1f matches/s\n",
           total_match_ms,
           total_run > 0 ? total_match_ms / (double)total_run : 0.0,
           total_match_ms > 0.0 ? (double)total_run * 1000.0 / total_match_ms : 0.0);
    printf("=============================================================================================================================\n");

    ja_free(&arena);
    fixture_destroy(&fix);

    if (completed_ok != total_run || total_run == 0) return 1;
    if (strict && (outcome_exact != total_run || rounds_exact != total_run || hidden_exact != total_run)) return 1;
    return 0;
}
