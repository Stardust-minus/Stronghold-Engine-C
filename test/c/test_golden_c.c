/* test/c/test_golden_c.c — Pure-C23 Standalone Golden Corpus Runner
 *
 * Executes canonical battle specs exported by test/golden/export_specs.mjs in 100% pure C23
 * (ZERO Node.js at runtime) using ShDataStore + ShBattle + ShHookBus + ShContentRulesCtx +
 * ShEnemyRulesCtx + ShDeviceManager + ShTokenManager + ShKitRegistry, and compares outputs
 * against official Stronghold-Protocol golden digests across all battle families.
 *
 * Environment variables (all optional; CLI flags override):
 *   SP_DATA_DIR         Directory containing Stronghold-Protocol data JSON files (default: ../Stronghold-Protocol/data)
 *   GOLDEN_SPECS_JSON   Path to exported specs JSON (default: $GOLDEN_SPECS_DIR/sh_golden_specs.json or /tmp/sh_golden_specs.json)
 *   GOLDEN_SPECS_DIR    Directory containing sh_golden_specs.json
 *
 * CLI flags:
 *   --family <name[,name]>   Filter to specific golden family/families (fields,bonds,roster,standins,diy)
 *   --scenario <substr>      Filter to scenarios whose id contains <substr>
 *   --fast                   Run only fast-subset scenarios
 *   --verbose                Print per-scenario line and per-unit mismatch details
 *   --fail-on-diff           Exit 1 if any scenario is not EXACT
 *   --strict                 Alias for --fail-on-diff
 *   --data-dir <path>        Override SP_DATA_DIR
 *   --specs <path>           Override GOLDEN_SPECS_JSON
 */

#define _POSIX_C_SOURCE 200809L

/* sh_data.h and sh_content.h both define a struct named ShBbEntry with different layouts;
 * alias sh_data.h's struct tag cleanly here without modifying engine headers. */
#define ShBbEntry ShDataBbEntry
#include "stronghold/sh_data.h"
#undef ShBbEntry

#include "stronghold/sh_content.h"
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

static uint32_t fnv1a_cstr(const char *s) {
    return s ? fnv1a_bytes(s, strlen(s)) : 2166136261u;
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
    JsonVal *vals;
    uint32_t val_count;
    uint32_t val_cap;

    uint32_t *elems;
    uint32_t elem_count;
    uint32_t elem_cap;

    JsonPair *pairs;
    uint32_t pair_count;
    uint32_t pair_cap;

    char *strs;
    uint32_t str_len;
    uint32_t str_cap;
} JsonArena;

typedef struct JsonParser {
    const char *src;
    size_t len;
    size_t pos;
    int32_t depth;
    bool err;
    JsonArena *a;

    uint32_t *tmp_elems;
    uint32_t tmp_elem_len;
    uint32_t tmp_elem_cap;

    JsonPair *tmp_pairs;
    uint32_t tmp_pair_len;
    uint32_t tmp_pair_cap;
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
    p->pos++; /* skip '"' */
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
    p->pos++; /* '[' */
    uint32_t base = p->tmp_elem_len;
    jp_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == ']') {
        p->pos++;
        uint32_t idx = ja_alloc(p->a, JT_ARR);
        if (idx == UINT32_MAX) { p->err = true; return UINT32_MAX; }
        p->a->vals[idx].len = 0;
        p->a->vals[idx].u.off = p->a->elem_count;
        return idx;
    }
    while (p->pos < p->len && !p->err) {
        uint32_t ev = jp_parse_val(p);
        if (p->err || ev == UINT32_MAX) { p->err = true; return UINT32_MAX; }
        if (p->tmp_elem_len >= p->tmp_elem_cap) {
            uint32_t nc = p->tmp_elem_cap ? p->tmp_elem_cap * 2u : 256u;
            uint32_t *ne = (uint32_t *)realloc(p->tmp_elems, (size_t)nc * sizeof(uint32_t));
            if (!ne) { p->err = true; return UINT32_MAX; }
            p->tmp_elems = ne;
            p->tmp_elem_cap = nc;
        }
        p->tmp_elems[p->tmp_elem_len++] = ev;
        jp_skip_ws(p);
        if (p->pos < p->len && p->src[p->pos] == ',') { p->pos++; continue; }
        if (p->pos < p->len && p->src[p->pos] == ']') { p->pos++; break; }
        p->err = true;
        return UINT32_MAX;
    }
    uint32_t count = p->tmp_elem_len - base;
    uint32_t idx = ja_alloc(p->a, JT_ARR);
    if (idx == UINT32_MAX || !ja_grow_elems(p->a, p->a->elem_count + count)) { p->err = true; return UINT32_MAX; }
    uint32_t off = p->a->elem_count;
    if (count > 0) memcpy(&p->a->elems[off], &p->tmp_elems[base], (size_t)count * sizeof(uint32_t));
    p->a->elem_count += count;
    p->tmp_elem_len = base;
    p->a->vals[idx].len = count;
    p->a->vals[idx].u.off = off;
    return idx;
}

static uint32_t jp_parse_obj(JsonParser *p) {
    p->pos++; /* '{' */
    uint32_t base = p->tmp_pair_len;
    jp_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == '}') {
        p->pos++;
        uint32_t idx = ja_alloc(p->a, JT_OBJ);
        if (idx == UINT32_MAX) { p->err = true; return UINT32_MAX; }
        p->a->vals[idx].len = 0;
        p->a->vals[idx].u.off = p->a->pair_count;
        return idx;
    }
    while (p->pos < p->len && !p->err) {
        jp_skip_ws(p);
        uint32_t klen = 0;
        uint32_t koff = jp_parse_string_raw(p, &klen);
        if (p->err || koff == UINT32_MAX) { p->err = true; return UINT32_MAX; }
        jp_skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != ':') { p->err = true; return UINT32_MAX; }
        p->pos++;
        uint32_t vidx = jp_parse_val(p);
        if (p->err || vidx == UINT32_MAX) { p->err = true; return UINT32_MAX; }
        if (p->tmp_pair_len >= p->tmp_pair_cap) {
            uint32_t nc = p->tmp_pair_cap ? p->tmp_pair_cap * 2u : 256u;
            JsonPair *np = (JsonPair *)realloc(p->tmp_pairs, (size_t)nc * sizeof(JsonPair));
            if (!np) { p->err = true; return UINT32_MAX; }
            p->tmp_pairs = np;
            p->tmp_pair_cap = nc;
        }
        JsonPair pr;
        pr.key_off = koff;
        pr.key_len = klen;
        pr.key_hash = fnv1a_bytes(p->a->strs + koff, klen);
        pr.val_idx = vidx;
        p->tmp_pairs[p->tmp_pair_len++] = pr;
        jp_skip_ws(p);
        if (p->pos < p->len && p->src[p->pos] == ',') { p->pos++; continue; }
        if (p->pos < p->len && p->src[p->pos] == '}') { p->pos++; break; }
        p->err = true;
        return UINT32_MAX;
    }
    uint32_t count = p->tmp_pair_len - base;
    uint32_t idx = ja_alloc(p->a, JT_OBJ);
    if (idx == UINT32_MAX || !ja_grow_pairs(p->a, p->a->pair_count + count)) { p->err = true; return UINT32_MAX; }
    uint32_t off = p->a->pair_count;
    if (count > 0) memcpy(&p->a->pairs[off], &p->tmp_pairs[base], (size_t)count * sizeof(JsonPair));
    p->a->pair_count += count;
    p->tmp_pair_len = base;
    p->a->vals[idx].len = count;
    p->a->vals[idx].u.off = off;
    return idx;
}

static uint32_t jp_parse_val(JsonParser *p) {
    jp_skip_ws(p);
    if (p->pos >= p->len || p->depth > 128) { p->err = true; return UINT32_MAX; }
    char c = p->src[p->pos];
    if (c == '{') { p->depth++; uint32_t r = jp_parse_obj(p); p->depth--; return r; }
    if (c == '[') { p->depth++; uint32_t r = jp_parse_arr(p); p->depth--; return r; }
    if (c == '"') {
        uint32_t slen = 0;
        uint32_t soff = jp_parse_string_raw(p, &slen);
        if (p->err || soff == UINT32_MAX) return UINT32_MAX;
        uint32_t idx = ja_alloc(p->a, JT_STR);
        if (idx == UINT32_MAX) { p->err = true; return UINT32_MAX; }
        p->a->vals[idx].len = slen;
        p->a->vals[idx].u.off = soff;
        return idx;
    }
    if (c == 't' && p->pos + 4 <= p->len && memcmp(p->src + p->pos, "true", 4) == 0) {
        p->pos += 4;
        uint32_t idx = ja_alloc(p->a, JT_BOOL);
        if (idx != UINT32_MAX) p->a->vals[idx].bval = 1;
        return idx;
    }
    if (c == 'f' && p->pos + 5 <= p->len && memcmp(p->src + p->pos, "false", 5) == 0) {
        p->pos += 5;
        uint32_t idx = ja_alloc(p->a, JT_BOOL);
        if (idx != UINT32_MAX) p->a->vals[idx].bval = 0;
        return idx;
    }
    if (c == 'n' && p->pos + 4 <= p->len && memcmp(p->src + p->pos, "null", 4) == 0) {
        p->pos += 4;
        return ja_alloc(p->a, JT_NULL);
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        const char *start = p->src + p->pos;
        char *endp = NULL;
        double v = strtod(start, &endp);
        if (!endp || endp == start) { p->err = true; return UINT32_MAX; }
        p->pos = (size_t)(endp - p->src);
        uint32_t idx = ja_alloc(p->a, JT_NUM);
        if (idx != UINT32_MAX) p->a->vals[idx].u.num = v;
        return idx;
    }
    p->err = true;
    return UINT32_MAX;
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
    size_t nread = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[nread] = '\0';

    ja_init(a, nread);
    JsonParser p;
    memset(&p, 0, sizeof(p));
    p.src = buf;
    p.len = nread;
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

static inline const JsonVal *jv(const JsonArena *a, uint32_t idx) {
    return (idx < a->val_count) ? &a->vals[idx] : NULL;
}

static uint32_t jobj_get(const JsonArena *a, uint32_t obj_idx, const char *key) {
    const JsonVal *v = jv(a, obj_idx);
    if (!v || v->type != JT_OBJ) return UINT32_MAX;
    size_t klen = strlen(key);
    uint32_t kh = fnv1a_bytes(key, klen);
    const JsonPair *pr = &a->pairs[v->u.off];
    for (uint32_t i = 0; i < v->len; i++) {
        if (pr[i].key_hash == kh && pr[i].key_len == klen &&
            memcmp(a->strs + pr[i].key_off, key, klen) == 0) {
            return pr[i].val_idx;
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

static bool jbool(const JsonArena *a, uint32_t idx, bool def) {
    const JsonVal *v = jv(a, idx);
    return (v && v->type == JT_BOOL) ? (v->bval != 0) : def;
}

/* =========================================================================
 * Stage Grid Rect Cache (exact per-rect SPFA flow fields without mutating ShDataStore)
 * ========================================================================= */

#define MAX_CACHED_GRIDS 64

typedef struct CachedGrid {
    int32_t stage_idx;
    ShRect rect;
    ShGrid grid;
} CachedGrid;

typedef struct GridCache {
    CachedGrid entries[MAX_CACHED_GRIDS];
    int32_t count;
} GridCache;

static const ShGrid *grid_cache_get(GridCache *gc, const ShDataStore *ds, int32_t stage_idx, ShRect rect) {
    for (int32_t i = 0; i < gc->count; i++) {
        CachedGrid *e = &gc->entries[i];
        if (e->stage_idx == stage_idx &&
            e->rect.r0 == rect.r0 && e->rect.r1 == rect.r1 &&
            e->rect.c0 == rect.c0 && e->rect.c1 == rect.c1) {
            return &e->grid;
        }
    }
    if (gc->count >= MAX_CACHED_GRIDS) return &ds->stages[stage_idx].grid;
    CachedGrid *e = &gc->entries[gc->count++];
    e->stage_idx = stage_idx;
    e->rect = rect;
    sh_grid_init(&e->grid, rect);
    const ShGrid *src = &ds->stages[stage_idx].grid;
    memcpy(e->grid.tiles, src->tiles, sizeof(e->grid.tiles));
    memcpy(e->grid.obstacle, src->obstacle, sizeof(e->grid.obstacle));
    sh_grid_finalize_tiles(&e->grid);
    sh_grid_prewarm(&e->grid);
    return &e->grid;
}

static void grid_cache_free(GridCache *gc) {
    for (int32_t i = 0; i < gc->count; i++) sh_grid_free(&gc->entries[i].grid);
    gc->count = 0;
}

/* =========================================================================
 * Mapping Helpers: Enums, Bonds, Bands, Items, Garrisons, Enemies, Bosses, Devices
 * ========================================================================= */

static ShBattleKind parse_battle_kind(const char *s) {
    if (!s) return SH_BATTLE_NORMAL;
    if (strcmp(s, "boss") == 0) return SH_BATTLE_BOSS;
    if (strcmp(s, "hidden") == 0) return SH_BATTLE_HIDDEN;
    if (strcmp(s, "unite") == 0) return SH_BATTLE_UNITE;
    return SH_BATTLE_NORMAL;
}

static ShEndReason parse_end_reason(const char *s) {
    if (!s) return SH_END_NONE;
    if (strcmp(s, "cleared") == 0) return SH_END_CLEARED;
    if (strcmp(s, "timeout") == 0) return SH_END_TIMEOUT;
    if (strcmp(s, "forced") == 0) return SH_END_FORCED;
    return SH_END_NONE;
}

static const char *end_reason_name(uint8_t r) {
    switch ((ShEndReason)r) {
        case SH_END_CLEARED: return "cleared";
        case SH_END_TIMEOUT: return "timeout";
        case SH_END_FORCED:  return "forced";
        default:             return "none";
    }
}

static ShDir parse_dir(const char *s) {
    if (!s) return SH_DIR_RIGHT;
    if (str_eq_ci(s, "UP")) return SH_DIR_UP;
    if (str_eq_ci(s, "DOWN")) return SH_DIR_DOWN;
    if (str_eq_ci(s, "LEFT")) return SH_DIR_LEFT;
    return SH_DIR_RIGHT;
}

static ShDmgType parse_dmg_type(const char *s) {
    if (!s) return SH_DMG_PHYS;
    if (str_eq_ci(s, "arts")) return SH_DMG_ARTS;
    if (str_eq_ci(s, "true")) return SH_DMG_TRUE;
    if (str_eq_ci(s, "elemental")) return SH_DMG_ELEMENTAL;
    if (str_eq_ci(s, "heal")) return SH_DMG_HEAL;
    return SH_DMG_PHYS;
}

static ShPriority parse_priority(const char *s) {
    if (!s) return SH_PRIO_NONE;
    if (str_eq_ci(s, "fly")) return SH_PRIO_FLY;
    if (str_eq_ci(s, "lowDef") || str_eq_ci(s, "lowestDef")) return SH_PRIO_LOW_DEF;
    if (str_eq_ci(s, "highDef") || str_eq_ci(s, "highestDef")) return SH_PRIO_HIGH_DEF;
    if (str_eq_ci(s, "ranged")) return SH_PRIO_RANGED;
    if (str_eq_ci(s, "lowestHp")) return SH_PRIO_LOWEST_HP;
    if (str_eq_ci(s, "highestHp")) return SH_PRIO_HIGHEST_HP;
    if (str_eq_ci(s, "lowestHpRatio")) return SH_PRIO_LOWEST_HP_RATIO;
    if (str_eq_ci(s, "highestAtk")) return SH_PRIO_HIGHEST_ATK;
    if (str_eq_ci(s, "boss")) return SH_PRIO_BOSS;
    if (str_eq_ci(s, "elite")) return SH_PRIO_ELITE;
    if (str_eq_ci(s, "notBurst")) return SH_PRIO_NOT_BURST;
    if (str_eq_ci(s, "ground")) return SH_PRIO_GROUND;
    if (str_eq_ci(s, "heaviest")) return SH_PRIO_HEAVIEST;
    if (str_eq_ci(s, "nearest")) return SH_PRIO_NEAREST;
    if (str_eq_ci(s, "farthest")) return SH_PRIO_FARTHEST;
    return SH_PRIO_NONE;
}

static uint64_t parse_bond_mask_csv(const char *csv) {
    uint64_t mask = 0u;
    if (!csv || !*csv) return 0u;
    char tok[48];
    const char *p = csv;
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == ';' || *p == '|') p++;
        if (!*p) break;
        size_t n = 0;
        while (*p && *p != ',' && *p != ';' && *p != '|' && *p != ' ') {
            if (n + 1 < sizeof(tok)) tok[n++] = *p;
            p++;
        }
        tok[n] = '\0';
        int32_t bid = sh_bonds_full_id_from_name(tok);
        if (bid >= 0 && bid < (int32_t)SH_FBOND_COUNT) mask |= SH_FBOND_BIT(bid);
    }
    return mask;
}

static uint32_t parse_enemy_tag_mask(const char *s) {
    if (!s || !*s) return 0u;
    uint32_t m = 0u;
    if (str_contains_ci(s, "animated")) m |= SH_ETAG_ANIMATED;
    if (str_contains_ci(s, "collapsal")) m |= SH_ETAG_COLLAPSAL;
    if (str_contains_ci(s, "drone")) m |= SH_ETAG_DRONE;
    if (str_contains_ci(s, "infection")) m |= SH_ETAG_INFECTION;
    if (str_contains_ci(s, "machine")) m |= SH_ETAG_MACHINE;
    if (str_contains_ci(s, "mutant")) m |= SH_ETAG_MUTANT;
    if (str_contains_ci(s, "origen")) m |= SH_ETAG_ORIGEN;
    if (str_contains_ci(s, "originiumarts")) m |= SH_ETAG_ORIGINIUMARTS;
    if (str_contains_ci(s, "sarkaz")) m |= SH_ETAG_SARKAZ;
    if (str_contains_ci(s, "seamonster")) m |= SH_ETAG_SEAMONSTER;
    return m;
}

#define MAX_GAR_CATALOG 512

typedef struct GarrisonCatalogEntry {
    char id[32];
    bool in_battle;
    ShFullGarrisonSpec spec;
    char give_garrison_id[32];
} GarrisonCatalogEntry;

typedef struct GarrisonCatalog {
    GarrisonCatalogEntry entries[MAX_GAR_CATALOG];
    int32_t count;
} GarrisonCatalog;

static const GarrisonCatalogEntry *gar_catalog_find(const GarrisonCatalog *cat, const char *gid) {
    if (!cat || !gid || !*gid) return NULL;
    for (int32_t i = 0; i < cat->count; i++) {
        if (strcmp(cat->entries[i].id, gid) == 0) return &cat->entries[i];
    }
    return NULL;
}

static void gar_catalog_load(GarrisonCatalog *cat, const char *data_dir) {
    memset(cat, 0, sizeof(*cat));
    if (!data_dir || !*data_dir) return;
    char path[512];
    snprintf(path, sizeof(path), "%s/garrisons.json", data_dir);
    JsonArena a;
    uint32_t root = UINT32_MAX;
    if (!json_load_file(path, &a, &root)) return;

    const JsonVal *rv = jv(&a, root);
    if (!rv || rv->type != JT_OBJ) { ja_free(&a); return; }
    const JsonPair *pairs = &a.pairs[rv->u.off];
    for (uint32_t i = 0; i < rv->len && cat->count < MAX_GAR_CATALOG; i++) {
        uint32_t go = pairs[i].val_idx;
        const JsonVal *gv = jv(&a, go);
        if (!gv || gv->type != JT_OBJ) continue;
        const char *ev = jstr(&a, jobj_get(&a, go, "eventType"), "");
        const char *gid = jstr(&a, jobj_get(&a, go, "garrisonId"), a.strs + pairs[i].key_off);
        const char *ek = jstr(&a, jobj_get(&a, go, "effectKey"), "");
        const char *desc = jstr(&a, jobj_get(&a, go, "desc"), "");
        uint32_t bb = jobj_get(&a, go, "bb");
        uint32_t bbs = jobj_get(&a, go, "bbStr");

        GarrisonCatalogEntry *e = &cat->entries[cat->count++];
        memset(e, 0, sizeof(*e));
        snprintf(e->id, sizeof(e->id), "%s", gid);
        e->in_battle = (strcmp(ev, "IN_BATTLE") == 0);

        ShFullGarrisonSpec *sp = &e->spec;
        snprintf(sp->garrison_id, sizeof(sp->garrison_id), "%s", gid);
        snprintf(sp->effect_key, sizeof(sp->effect_key), "%s", ek);
        sp->unit_slot = -1;
        sp->grant_spec_idx = -1;
        sp->divide_num = jnum(&a, jobj_get(&a, bb, "divide_num"), 1.0);
        if (sp->divide_num <= 0.0) sp->divide_num = 1.0;

        /* Bond target mode */
        const char *bt = jstr(&a, jobj_get(&a, bbs, "bond_type"), "");
        if (strcmp(bt, "bond_self") == 0) sp->bond_type = SH_GAR_BT_SELF;
        else if (strcmp(bt, "bond_actived_maxstack") == 0) sp->bond_type = SH_GAR_BT_ACTIVED_MAXSTACK;
        else if (strcmp(bt, "bond_allinrange") == 0) sp->bond_type = SH_GAR_BT_ALL_IN_RANGE;
        else sp->bond_type = SH_GAR_BT_BY_ID;

        sp->bond_mask = parse_bond_mask_csv(jstr(&a, jobj_get(&a, bbs, "bond_id"), NULL));
        sp->filter_bond_mask = parse_bond_mask_csv(jstr(&a, jobj_get(&a, bbs, "check_bond_id"), NULL));

        /* Add type & amount */
        const char *at = jstr(&a, jobj_get(&a, bbs, "bond_add_type"), "");
        if (strcmp(at, "by_charcount_samerow") == 0) sp->add_type = SH_GAR_AT_SAMEROW;
        else if (strcmp(at, "by_charlevel") == 0) sp->add_type = SH_GAR_AT_CHARLEVEL;
        else sp->add_type = SH_GAR_AT_BY_COUNT;

        double ac = jnum(&a, jobj_get(&a, bb, "bond_add_count"), 0.0);
        if (ac == 0.0) ac = jnum(&a, jobj_get(&a, bb, "bond_add_count_multi"), 0.0);
        sp->add_count = ac;

        int32_t chk = jint(&a, jobj_get(&a, bb, "check_cnt"), 0);
        if (chk == 0) chk = jint(&a, jobj_get(&a, bb, "consume_count"), 0);
        if (chk == 0) chk = jint(&a, jobj_get(&a, bb, "check_count"), 0);
        sp->check_cnt = chk;

        sp->max_per_battle = jint(&a, jobj_get(&a, bb, "max_add_count_per_battle"), 0);
        uint32_t prob_idx = jobj_get(&a, bb, "prob");
        if (jv(&a, prob_idx) && jv(&a, prob_idx)->type == JT_NUM) {
            sp->has_prob = true;
            sp->prob = jnum(&a, prob_idx, 1.0);
        }

        /* Condition & range */
        const char *ck = jstr(&a, jobj_get(&a, bbs, "conditionkey"), "");
        if (str_contains_ci(ck, "samerow")) {
            sp->cond_type = SH_GAR_COND_SAME_ROW;
            sp->cond_count = jint(&a, jobj_get(&a, bb, "check_count"), 2);
        } else if (str_contains_ci(ck, "samecol")) {
            sp->cond_type = SH_GAR_COND_SAME_COL;
            sp->cond_count = jint(&a, jobj_get(&a, bb, "check_count"), 2);
        }
        const char *rid = jstr(&a, jobj_get(&a, bbs, "range_id"), "");
        if (rid && *rid) snprintf(sp->range_id, sizeof(sp->range_id), "%s", rid);
        else sp->use_attack_range = true;

        /* Status & enemy tag checks */
        int32_t abf = jint(&a, jobj_get(&a, bb, "check_ab_flag"), -1);
        if (abf == 16) sp->watch_status = SH_STATUS_FREEZE;
        else if (abf == 33) sp->watch_status = SH_STATUS_FEAR;
        else if (abf == 1) sp->watch_status = SH_STATUS_STUN;
        else if (abf == 8) sp->watch_status = SH_STATUS_SLEEP;
        else if (abf == 2) { sp->watch_status = SH_STATUS_BIND; sp->check_bind = true; }
        sp->check_sluggish = jnum(&a, jobj_get(&a, bb, "check_sluggish"), 0.0) > 0.0;
        sp->check_enemy_tag = parse_enemy_tag_mask(jstr(&a, jobj_get(&a, bbs, "check_tag"), NULL));

        /* Stat fields */
        sp->atk = jnum(&a, jobj_get(&a, bb, "atk"), 0.0);
        sp->max_hp = jnum(&a, jobj_get(&a, bb, "max_hp"), 0.0);
        sp->def = jnum(&a, jobj_get(&a, bb, "def"), 0.0);
        sp->aspd = jnum(&a, jobj_get(&a, bb, "attack_speed"), 0.0);
        sp->hp_regen = jnum(&a, jobj_get(&a, bb, "hp_recovery_per_sec"), 0.0);
        sp->sp_recovery = jnum(&a, jobj_get(&a, bb, "sp_recovery_per_sec"), 0.0);
        sp->respawn_time = jnum(&a, jobj_get(&a, bb, "respawn_time"), 0.0);
        sp->duration = jnum(&a, jobj_get(&a, bb, "duration"), 0.0);
        sp->damage_scale_per_stack = jnum(&a, jobj_get(&a, bb, "damage_scale_per_stack"), 0.0);
        sp->extra_cnt = jnum(&a, jobj_get(&a, bb, "extra_cnt"), 0.0);

        /* Desc-driven flags for ADD_BOND grant scope & selfkillenemy/selfdead */
        if (strcmp(ek, "ADD_BOND") == 0) {
            const char *give_id = jstr(&a, jobj_get(&a, bbs, "give_garrison_id"), "");
            snprintf(e->give_garrison_id, sizeof(e->give_garrison_id), "%s", give_id);
            if (strstr(desc, "所有") != NULL) sp->grant_scope = SH_GAR_GRANT_ALL_OWN;
            else if (strstr(desc, "最右") != NULL) sp->grant_scope = SH_GAR_GRANT_RIGHTMOST_ROW;
            else if (strstr(desc, "自身和身前") != NULL) sp->grant_scope = SH_GAR_GRANT_SELF_AND_FRONT;
            else sp->grant_scope = SH_GAR_GRANT_FRONT;
        }
        if (strcmp(ek, "act1autochess_gar_event_selfkillenemy") == 0 && strstr(desc, "我方干员") != NULL) {
            sp->include_ally_ops = true;
        }
        if (strcmp(ek, "act1autochess_gar_event_selfdead") == 0 &&
            (strstr(desc, "替身") != NULL || strstr(desc, "傀儡") != NULL)) {
            sp->on_doll_swap = true;
        }
    }
    ja_free(&a);
}

#define MAX_MOD_CATALOG 512

typedef struct ModuleCatalogEntry {
    char id[48];
    ShBlackboard bb;
    bool has_pot_below;
    int32_t pot_min;
    ShBlackboard bb_below;
} ModuleCatalogEntry;

typedef struct ModuleCatalog {
    ModuleCatalogEntry entries[MAX_MOD_CATALOG];
    int32_t count;
} ModuleCatalog;

static const ModuleCatalogEntry *mod_catalog_find(const ModuleCatalog *cat, const char *mid) {
    if (!cat || !mid || !*mid) return NULL;
    for (int32_t i = 0; i < cat->count; i++) {
        if (strcmp(cat->entries[i].id, mid) == 0) return &cat->entries[i];
    }
    return NULL;
}

static void mod_catalog_merge_bb(const JsonArena *a, uint32_t bb_idx, ShBlackboard *dst) {
    const JsonVal *ov = jv(a, bb_idx);
    if (!ov || ov->type != JT_OBJ) return;
    const JsonPair *pr = &a->pairs[ov->u.off];
    for (uint32_t i = 0; i < ov->len; i++) {
        const JsonVal *vv = jv(a, pr[i].val_idx);
        if (vv && vv->type == JT_NUM) {
            double existing = 0.0;
            const char *key = a->strs + pr[i].key_off;
            if (!sh_bb_get(dst, key, &existing)) {
                sh_bb_set(dst, key, vv->u.num);
            }
        }
    }
}

static void mod_catalog_ingest_modules_arr(ModuleCatalog *cat, const JsonArena *a, uint32_t mods_idx) {
    const JsonVal *mv = jv(a, mods_idx);
    if (!mv || mv->type != JT_ARR) return;
    for (uint32_t mi = 0; mi < mv->len; mi++) {
        uint32_t mo = a->elems[mv->u.off + mi];
        const char *mid = jstr(a, jobj_get(a, mo, "uniEquipId"), NULL);
        if (!mid || !*mid) continue;
        int32_t idx = -1;
        for (int32_t k = 0; k < cat->count; k++) {
            if (strcmp(cat->entries[k].id, mid) == 0) { idx = k; break; }
        }
        if (idx < 0) {
            if (cat->count >= MAX_MOD_CATALOG) continue;
            idx = cat->count++;
            memset(&cat->entries[idx], 0, sizeof(cat->entries[idx]));
            snprintf(cat->entries[idx].id, sizeof(cat->entries[idx].id), "%s", mid);
            sh_bb_init(&cat->entries[idx].bb);
            sh_bb_init(&cat->entries[idx].bb_below);
        }
        ModuleCatalogEntry *e = &cat->entries[idx];
        uint32_t tcs_idx = jobj_get(a, mo, "talentChanges");
        const JsonVal *tcv = jv(a, tcs_idx);
        if (!tcv || tcv->type != JT_ARR) continue;
        for (uint32_t ti = 0; ti < tcv->len; ti++) {
            uint32_t tc = a->elems[tcv->u.off + ti];
            int32_t tidx = jint(a, jobj_get(a, tc, "talentIndex"), 0);
            if (tidx != -1) continue;
            mod_catalog_merge_bb(a, jobj_get(a, tc, "bb"), &e->bb);
            uint32_t pb_idx = jobj_get(a, tc, "potBelow");
            if (jv(a, pb_idx) && jv(a, pb_idx)->type == JT_OBJ) {
                e->has_pot_below = true;
                e->pot_min = jint(a, jobj_get(a, tc, "potMin"), 2);
                mod_catalog_merge_bb(a, jobj_get(a, pb_idx, "bb"), &e->bb_below);
            }
        }
    }
}

static void mod_catalog_load(ModuleCatalog *cat, const char *data_dir) {
    memset(cat, 0, sizeof(*cat));
    if (!data_dir || !*data_dir) return;
    char path[512];
    /* 1. chess.json */
    snprintf(path, sizeof(path), "%s/chess.json", data_dir);
    {
        JsonArena a;
        uint32_t root = UINT32_MAX;
        if (json_load_file(path, &a, &root)) {
            const JsonVal *rv = jv(&a, root);
            if (rv && rv->type == JT_OBJ) {
                const JsonPair *pairs = &a.pairs[rv->u.off];
                for (uint32_t i = 0; i < rv->len; i++) {
                    mod_catalog_ingest_modules_arr(cat, &a, jobj_get(&a, pairs[i].val_idx, "modules"));
                }
            }
            ja_free(&a);
        }
    }
    /* 2. backups.json -> units -> * -> forms -> * -> modules */
    snprintf(path, sizeof(path), "%s/backups.json", data_dir);
    {
        JsonArena a;
        uint32_t root = UINT32_MAX;
        if (json_load_file(path, &a, &root)) {
            uint32_t units_idx = jobj_get(&a, root, "units");
            const JsonVal *uv = jv(&a, units_idx);
            if (uv && uv->type == JT_OBJ) {
                const JsonPair *upairs = &a.pairs[uv->u.off];
                for (uint32_t i = 0; i < uv->len; i++) {
                    uint32_t forms_idx = jobj_get(&a, upairs[i].val_idx, "forms");
                    const JsonVal *fv = jv(&a, forms_idx);
                    if (!fv || fv->type != JT_OBJ) continue;
                    const JsonPair *fpairs = &a.pairs[fv->u.off];
                    for (uint32_t j = 0; j < fv->len; j++) {
                        mod_catalog_ingest_modules_arr(cat, &a, jobj_get(&a, fpairs[j].val_idx, "modules"));
                    }
                }
            }
            ja_free(&a);
        }
    }
}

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

    ShRouteLeg *fin = &out->legs[out->leg_count++];
    memset(fin, 0, sizeof(*fin));
    fin->type = SH_LEG_MOVE;
    fin->r = end_r;
    fin->c = end_c;
}

/* =========================================================================
 * Scenario Execution & Comparison Structures
 * ========================================================================= */

typedef enum MatchGrade {
    GRADE_EXACT = 0,
    GRADE_OUTCOME_MATCH = 1,
    GRADE_CLOSE = 2,
    GRADE_DIFF = 3
} MatchGrade;

typedef struct ScenarioReport {
    char id[64];
    char family[24];
    MatchGrade grade;
    double elapsed_ms;

    uint8_t exp_reason, act_reason;
    int32_t exp_ticks, act_ticks;
    int32_t exp_killed, act_killed;
    int32_t exp_total, act_total;
    int32_t exp_leaked, act_leaked;
    int64_t exp_boss_hp, act_boss_hp;
    int64_t exp_dmg, act_dmg;
    int64_t exp_heal, act_heal;

    int32_t unit_count_exp;
    int32_t unit_alive_mismatches;
    int32_t unit_kills_diff;
    double  unit_dmg_rel_err;

    double diff_score;
    char root_cause[48];
} ScenarioReport;

typedef struct FamilyStats {
    char name[24];
    int32_t total;
    int32_t exact;
    int32_t outcome_match;
    int32_t close;
    int32_t diff;
    double elapsed_ms;
} FamilyStats;

typedef struct RunnerScratch {
    ShHookBus bus;
    ShOpKitRegistry opkit_reg;
    ShKitRuntime kit_rt;
    ShEnemyFullCtx enemy_full;
    ShCombatSystemsSpec sys_spec;
    ShCombatSystemsCtx sys_ctx;
    ShDeviceManager dm;
    GarrisonCatalog gar_cat;
    ModuleCatalog mod_cat;
} RunnerScratch;

static int32_t find_player_idx(char player_ids[SH_MAX_PLAYERS][32], int32_t count, const char *pid) {
    if (!pid || !*pid) return 0;
    for (int32_t i = 0; i < count; i++) {
        if (strcmp(player_ids[i], pid) == 0) return i;
    }
    return 0;
}

static void fill_bb_from_json(const JsonArena *a, uint32_t obj_idx, ShBlackboard *bb) {
    sh_bb_init(bb);
    const JsonVal *ov = jv(a, obj_idx);
    if (!ov || ov->type != JT_OBJ) return;
    const JsonPair *pr = &a->pairs[ov->u.off];
    for (uint32_t i = 0; i < ov->len; i++) {
        const JsonVal *vv = jv(a, pr[i].val_idx);
        if (vv && vv->type == JT_NUM) {
            sh_bb_set(bb, a->strs + pr[i].key_off, vv->u.num);
        }
    }
}

/* Official SP_DRAFT battle choice cards (playerEffects: allybuff_select_* / enemydebuff_select_*) */
typedef struct GoldenPEPlayer {
    double heal_on_damaged;   /* allybuff_select_11 (+50 HP per damage hit) */
    double res_pen_flat;      /* allybuff_select_13 (+20 RES ignore when bench >= 3) */
    double respawn_mul;       /* allybuff_select_14 (0.5x respawn when any row has >= 3 ops) */
    double full_hp_atk_pct;   /* allybuff_select_18 (+0.30 ATK/DEF at full HP) */
    double full_hp_def_pct;
    double def_pen_pct;       /* allybuff_select_19 (0.30 DEF ignore when bench == 0) */
    double en_all_atk_mul;    /* enemydebuff_select_1 */
    double en_all_def_add;    /* enemydebuff_select_2 */
    double en_all_res_add;    /* enemydebuff_select_3 */
    double en_el_atk_mul;     /* enemydebuff_select_4 */
    double en_el_def_add;     /* enemydebuff_select_5 */
    double en_el_res_add;     /* enemydebuff_select_6 */
    double en_bs_atk_mul;     /* enemydebuff_select_7 */
    double en_bs_def_add;     /* enemydebuff_select_8 */
    double en_bs_res_add;     /* enemydebuff_select_9 */
    bool   has_any;
} GoldenPEPlayer;

typedef struct GoldenPECtx {
    GoldenPEPlayer p[SH_MAX_PLAYERS];
    bool any_active;
} GoldenPECtx;

static void golden_pe_init(GoldenPECtx *pe) {
    memset(pe, 0, sizeof(*pe));
    for (int32_t i = 0; i < SH_MAX_PLAYERS; i++) {
        pe->p[i].respawn_mul = 1.0;
        pe->p[i].en_all_atk_mul = 1.0;
        pe->p[i].en_el_atk_mul = 1.0;
        pe->p[i].en_bs_atk_mul = 1.0;
    }
}

static void golden_pe_add_effect(GoldenPECtx *pe, int32_t pidx, const char *eid, int32_t bench_cnt) {
    if (!pe || !eid || pidx < 0 || pidx >= SH_MAX_PLAYERS) return;
    GoldenPEPlayer *gp = &pe->p[pidx];
    if (strcmp(eid, "allybuff_select_11") == 0) {
        gp->heal_on_damaged += 50.0; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "allybuff_select_13") == 0) {
        (void)bench_cnt;
        gp->res_pen_flat += 20.0; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "allybuff_select_14") == 0) {
        gp->respawn_mul *= 0.5; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "allybuff_select_18") == 0) {
        gp->full_hp_atk_pct += 0.3; gp->full_hp_def_pct += 0.3; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "allybuff_select_19") == 0) {
        gp->def_pen_pct += 0.3; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "enemydebuff_select_1") == 0) {
        gp->en_all_atk_mul *= 0.95; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "enemydebuff_select_2") == 0) {
        gp->en_all_def_add -= 100.0; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "enemydebuff_select_3") == 0) {
        gp->en_all_res_add -= 3.0; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "enemydebuff_select_4") == 0) {
        gp->en_el_atk_mul *= 0.94; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "enemydebuff_select_5") == 0) {
        gp->en_el_def_add -= 150.0; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "enemydebuff_select_6") == 0) {
        gp->en_el_res_add -= 5.0; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "enemydebuff_select_7") == 0) {
        gp->en_bs_atk_mul *= 0.93; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "enemydebuff_select_8") == 0) {
        gp->en_bs_def_add -= 200.0; gp->has_any = pe->any_active = true;
    } else if (strcmp(eid, "enemydebuff_select_9") == 0) {
        gp->en_bs_res_add -= 7.0; gp->has_any = pe->any_active = true;
    }
}

static void golden_pe_sync_full_hp(ShBattle *b, const GoldenPECtx *pe) {
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        ShUnit *u = &b->units[s];
        if (!u->alive || !u->deployed || u->kind != SH_KIND_OP) continue;
        if (u->player_idx < 0 || u->player_idx >= SH_MAX_PLAYERS) continue;
        const GoldenPEPlayer *gp = &pe->p[u->player_idx];
        if (!(gp->full_hp_atk_pct > 0.0 || gp->full_hp_def_pct > 0.0)) continue;
        const ShUnitStats *st = sh_unit_stats_fast(b, u);
        bool is_full = (u->hp >= st->max_hp - 1e-6);
        ShKitBuffSpec bs;
        memset(&bs, 0, sizeof(bs));
        bs.atk_pct = gp->full_hp_atk_pct;
        bs.def_pct = gp->full_hp_def_pct;
        bs.persist = true;
        sh_kit_hold_buff(b, s, s, "choice:allybuff_18", is_full, &bs);
    }
}

static void golden_pe_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    const GoldenPECtx *pe = (const GoldenPECtx *)ud;
    if (!b || !hc || !pe || !(hc->amount > 0.0)) return;
    if (hc->target_slot < 0 || hc->target_slot >= b->unit_count) return;
    ShUnit *u = &b->units[hc->target_slot];
    if (!u->alive || u->side != SH_SIDE_ALLY || u->kind == SH_KIND_DEVICE) return;
    if (u->player_idx < 0 || u->player_idx >= SH_MAX_PLAYERS) return;
    const GoldenPEPlayer *gp = &pe->p[u->player_idx];
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    if (gp->heal_on_damaged > 0.0 && u->deployed && u->hp > 0.0) {
        sh_heal_unit(b, -1, hc->target_slot, gp->heal_on_damaged, false);
    }
    if (u->kind == SH_KIND_OP && (gp->full_hp_atk_pct > 0.0 || gp->full_hp_def_pct > 0.0)) {
        golden_pe_sync_full_hp(b, pe);
    }
}

static void golden_pe_on_spawn(ShBattle *b, ShHookCtx *hc, void *ud) {
    const GoldenPECtx *pe = (const GoldenPECtx *)ud;
    if (!b || !hc || !pe || hc->unit_slot < 0 || hc->unit_slot >= b->unit_count) return;
    ShUnit *e = &b->units[hc->unit_slot];
    if (!e->alive || e->side != SH_SIDE_ENEMY) return;
    int32_t pidx = e->player_idx;
    if (pidx < 0 || pidx >= SH_MAX_PLAYERS) pidx = 0;
    const GoldenPEPlayer *gp = &pe->p[pidx];
    if (!gp->has_any) return;
    double am = gp->en_all_atk_mul;
    double da = gp->en_all_def_add;
    double ra = gp->en_all_res_add;
    const ShUnitBase *eb = sh_unit_base_ro(b, e);
    uint8_t rk = eb ? eb->rank : (uint8_t)SH_RANK_NORMAL;
    if (rk == SH_RANK_ELITE) {
        am *= gp->en_el_atk_mul; da += gp->en_el_def_add; ra += gp->en_el_res_add;
    } else if (rk == SH_RANK_BOSS || e->is_boss) {
        am *= gp->en_bs_atk_mul; da += gp->en_bs_def_add; ra += gp->en_bs_res_add;
    }
    if (am != 1.0 || da != 0.0 || ra != 0.0) {
        ShKitBuffSpec eb;
        memset(&eb, 0, sizeof(eb));
        eb.atk_mul = am;
        eb.def_flat = da;
        eb.res_flat = ra;
        eb.persist = true;
        sh_kit_add_buff(b, hc->unit_slot, hc->unit_slot, "choice:enemy_debuff", &eb);
    }
}

static void golden_pe_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    const GoldenPECtx *pe = (const GoldenPECtx *)ud;
    if (!b || !pe) return;
    golden_pe_sync_full_hp(b, pe);
}

static void golden_pe_apply_start(ShBattle *b, ShHookBus *bus, GoldenPECtx *pe) {
    if (!b || !bus || !pe || !pe->any_active) return;
    for (int32_t pidx = 0; pidx < SH_MAX_PLAYERS; pidx++) {
        GoldenPEPlayer *gp = &pe->p[pidx];
        if (!gp->has_any) continue;
        /* allybuff_select_14: requires >= 3 deployed ops in the same row */
        if (gp->respawn_mul < 1.0) {
            int32_t row_cnt[SH_ROWS];
            memset(row_cnt, 0, sizeof(row_cnt));
            bool row_ok = false;
            for (int32_t i = 0; i < b->ally_count; i++) {
                ShUnit *u = &b->units[b->ally_slots[i]];
                if (u->alive && u->deployed && u->kind == SH_KIND_OP && u->player_idx == pidx &&
                    u->tile_r >= 0 && u->tile_r < SH_ROWS) {
                    if (++row_cnt[u->tile_r] >= 3) row_ok = true;
                }
            }
            if (row_ok && b->ally_ranges) {
                for (int32_t i = 0; i < b->ally_count; i++) {
                    ShUnit *u = &b->units[b->ally_slots[i]];
                    if (u->kind == SH_KIND_OP && u->player_idx == pidx && u->ally_idx >= 0) {
                        b->ally_ranges[u->ally_idx].base.respawn_time *= gp->respawn_mul;
                    }
                }
            }
        }
        /* allybuff_select_13 / 19: static pen buffs on all ops of player */
        if (gp->res_pen_flat > 0.0 || gp->def_pen_pct > 0.0) {
            ShKitBuffSpec pb;
            memset(&pb, 0, sizeof(pb));
            pb.res_ignore_flat = gp->res_pen_flat;
            pb.def_ignore_pct = gp->def_pen_pct;
            pb.persist = true;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t s = b->ally_slots[i];
                ShUnit *u = &b->units[s];
                if (u->kind == SH_KIND_OP && u->player_idx == pidx) {
                    sh_kit_add_buff(b, s, s, "choice:ally_pen", &pb);
                }
            }
        }
    }
    golden_pe_sync_full_hp(b, pe);
    sh_hooks_on(bus, SH_HOOK_DAMAGED, golden_pe_on_damaged, pe, 10, -1, false);
    sh_hooks_on(bus, SH_HOOK_TICK,    golden_pe_on_tick,    pe, 10, -1, false);
}

static bool g_dump_units = false;

static bool run_one_scenario(const ShDataStore *ds, GridCache *gc, RunnerScratch *sc_ctx,
                             const JsonArena *a, uint32_t sc_idx,
                             bool verbose, ScenarioReport *rep) {
    memset(rep, 0, sizeof(*rep));
    double t0 = now_ms();

    const char *id = jstr(a, jobj_get(a, sc_idx, "id"), "unknown");
    const char *family = jstr(a, jobj_get(a, sc_idx, "family"), "unknown");
    snprintf(rep->id, sizeof(rep->id), "%s", id);
    snprintf(rep->family, sizeof(rep->family), "%s", family);

    const char *kind_s = jstr(a, jobj_get(a, sc_idx, "kind"), "normal");
    ShBattleKind kind = parse_battle_kind(kind_s);
    const char *stage_id = jstr(a, jobj_get(a, sc_idx, "stageId"), "");
    int32_t stage_idx = sh_data_find_stage(ds, stage_id);
    if (stage_idx < 0) stage_idx = 0;

    uint32_t seed = (uint32_t)jnum(a, jobj_get(a, sc_idx, "seed"), 1.0);
    double time_limit = jnum(a, jobj_get(a, sc_idx, "timeLimit"), -1.0);
    double cap = jnum(a, jobj_get(a, sc_idx, "cap"), -1.0);

    uint32_t rect_idx = jobj_get(a, sc_idx, "rect");
    ShRect rect = {
        jint(a, jobj_get(a, rect_idx, "r0"), 9),
        jint(a, jobj_get(a, rect_idx, "r1"), 12),
        jint(a, jobj_get(a, rect_idx, "c0"), 0),
        jint(a, jobj_get(a, rect_idx, "c1"), 10),
    };

    uint32_t flags_idx = jobj_get(a, sc_idx, "flags");
    ShBattleConfig bcfg;
    sh_battle_config_default(&bcfg);
    bcfg.seed = seed ? seed : 1u;
    bcfg.kind = (uint8_t)kind;
    bcfg.rect = rect;
    bcfg.time_limit = (time_limit > 0.0) ? time_limit : SH_MAX_BATTLE_TIME;
    bcfg.dp_init = jnum(a, jobj_get(a, flags_idx, "dpInit"), 10.0);
    bcfg.dp_per_sec = jnum(a, jobj_get(a, flags_idx, "dpPerSec"), 1.0);
    bcfg.dp_max = jnum(a, jobj_get(a, flags_idx, "dpMax"), 99.0);

    uint32_t boss_idx = jobj_get(a, sc_idx, "boss");
    if (jv(a, boss_idx) && jv(a, boss_idx)->type == JT_OBJ) {
        double pmax = jnum(a, jobj_get(a, boss_idx, "poolMax"), 0.0);
        double php = jnum(a, jobj_get(a, boss_idx, "poolHp"), pmax);
        if (pmax > 0.0) {
            bcfg.has_shared_boss = true;
            bcfg.shared_boss_hp = php;
            bcfg.shared_boss_max_hp = pmax;
        }
    }

    ShBattle *b = sh_battle_create(&bcfg);
    if (!b) return false;
    sh_battle_reserve(b, 512, 64, 256, 256);

    /* Hook bus + terrains + stage grid */
    sh_hooks_init(&sc_ctx->bus);
    sh_battle_attach_hooks(b, &sc_ctx->bus);
    sh_battle_enable_terrains(b, true);

    const ShGrid *sgrid = grid_cache_get(gc, ds, stage_idx, rect);
    sh_battle_attach_shared_grid(b, sgrid);

    /* Reset full 1:1 content contexts (277 kits, 322 enemies/bosses, 27 bonds/136 items/34 garrisons/40 bands) */
    sh_kit_runtime_init(&sc_ctx->kit_rt);
    sh_kit_runtime_install(&sc_ctx->kit_rt, b, &sc_ctx->bus, &sc_ctx->opkit_reg);
    sh_enemies_full_init(&sc_ctx->enemy_full, b, ds);
    sh_combat_systems_spec_init(&sc_ctx->sys_spec);
    sc_ctx->sys_spec.ctx = &sc_ctx->sys_ctx;
    sh_devices_init(&sc_ctx->dm);

    /* Stage devices (platforms, mounds, crates) matching upstream summons.js _spawnStageDevices */
    bool elevated_tiles[SH_TILES];
    memset(elevated_tiles, 0, sizeof(elevated_tiles));
    {
        const ShStageDef *stdef = &ds->stages[stage_idx];
        for (int32_t di = 0; di < stdef->device_count; di++) {
            const ShStageDevice *sd = &stdef->devices[di];
            if (sd->hidden || !sd->active) continue;
            if (!sh_grid_in_rect(sgrid, sd->r, sd->c)) continue;
            if (strcmp(sd->type, "platform") == 0 || strcmp(sd->type, "mound") == 0) {
                elevated_tiles[sd->r * SH_COLS + sd->c] = true;
                ShStageDeviceSpec dspec;
                sh_device_spec_init(&dspec, SH_DEV_MOUND, sd->r, sd->c, (ShDir)sd->dir);
                dspec.active = true;
                dspec.mound_blocks_ground = true;
                sh_devices_add(&sc_ctx->dm, &dspec);
            } else if (strcmp(sd->type, "crate") == 0) {
                ShStageDeviceSpec dspec;
                sh_device_spec_init(&dspec, SH_DEV_CRATE, sd->r, sd->c, (ShDir)sd->dir);
                dspec.active = true;
                dspec.crate_hp = 100.0;
                dspec.player_idx = 0;
                sh_devices_add(&sc_ctx->dm, &dspec);
            }
        }
        sh_devices_install(&sc_ctx->dm, b, &sc_ctx->bus);
    }

    bool layer_gains_enabled = jbool(a, jobj_get(a, flags_idx, "layerGainsEnabled"), true);
    const char *mode_id_s = jstr(a, jobj_get(a, sc_idx, "modeId"), "");
    bool is_reg_mode = str_contains_ci(mode_id_s, "act3") || str_contains_ci(mode_id_s, "regulation");

    /* Players & Allies */
    char player_ids[SH_MAX_PLAYERS][32];
    int32_t player_count = 0;
    int32_t unit_uid_to_slot[SH_MAX_ALLIES];
    int32_t unit_uid_val[SH_MAX_ALLIES];
    int32_t unit_pidx_val[SH_MAX_ALLIES];
    int32_t unit_map_count = 0;

    typedef struct CarryPending {
        int32_t slot;
        bool has_down;
        bool down;
        bool has_hp_pct;
        double hp_pct;
        bool has_sp;
        double sp;
    } CarryPending;
    CarryPending carries[SH_MAX_ALLIES];
    int32_t carry_count = 0;

    GoldenPECtx pe_ctx;
    golden_pe_init(&pe_ctx);

    uint32_t players_idx = jobj_get(a, sc_idx, "players");
    const JsonVal *plv = jv(a, players_idx);
    if (plv && plv->type == JT_ARR) {
        for (uint32_t pi = 0; pi < plv->len && player_count < SH_MAX_PLAYERS; pi++) {
            uint32_t p = a->elems[plv->u.off + pi];
            const char *pid_s = jstr(a, jobj_get(a, p, "playerId"), "p1");
            const char *side_s = jstr(a, jobj_get(a, p, "side"), "L");
            const char *coords_s = jstr(a, jobj_get(a, p, "coords"), "board");
            int32_t col_off = jint(a, jobj_get(a, p, "colOffset"), 0);
            bool boss_like = (kind == SH_BATTLE_BOSS || kind == SH_BATTLE_HIDDEN);
            bool mirror = boss_like && (strcmp(side_s, "R") == 0);
            bool coords_field = (strcmp(coords_s, "field") == 0);

            int32_t pidx = sh_battle_add_player(b, (int32_t)pi + 1, col_off, mirror, coords_field);
            if (pidx < 0) continue;
            snprintf(player_ids[pidx], sizeof(player_ids[pidx]), "%s", pid_s);
            player_count++;

            ShCsysPlayerSpec *pspec = &sc_ctx->sys_spec.players[pidx];
            pspec->disable_in_battle_layers = !layer_gains_enabled;
            pspec->is_regulation_mode = is_reg_mode;

            /* Bonds (all 27 official bonds) */
            uint32_t bonds_idx = jobj_get(a, p, "bonds");
            const JsonVal *bv = jv(a, bonds_idx);
            if (bv && bv->type == JT_OBJ) {
                const JsonPair *bpr = &a->pairs[bv->u.off];
                for (uint32_t bi = 0; bi < bv->len; bi++) {
                    const char *bname = a->strs + bpr[bi].key_off;
                    int32_t bid = sh_bonds_full_id_from_name(bname);
                    if (bid < 0 || bid >= (int32_t)SH_FBOND_COUNT) continue;
                    uint32_t bo = bpr[bi].val_idx;
                    pspec->bonds[bid].active = jbool(a, jobj_get(a, bo, "active"), false);
                    pspec->bonds[bid].tier = jint(a, jobj_get(a, bo, "tier"), 0);
                    pspec->bonds[bid].count = jint(a, jobj_get(a, bo, "count"), 0);
                    pspec->bonds[bid].layers = jint(a, jobj_get(a, bo, "layers"), 0);
                    pspec->bonds[bid].variant = is_reg_mode ? SH_BOND_VAR_REGULATION : SH_BOND_VAR_DEFAULT;
                }
            }

            /* Band (all 40 official bands) */
            const char *band_id = jstr(a, jobj_get(a, p, "bandId"), NULL);
            if (band_id && *band_id) {
                snprintf(pspec->band_id, sizeof(pspec->band_id), "%s", band_id);
            }

            /* PlayerEffects (SP_DRAFT battle choice cards: allybuff_select_* / enemydebuff_select_*) */
            uint32_t pe_idx = jobj_get(a, p, "playerEffects");
            const JsonVal *pev = jv(a, pe_idx);
            if (pev && pev->type == JT_ARR) {
                for (uint32_t pei = 0; pei < pev->len; pei++) {
                    const char *eid = jstr(a, a->elems[pev->u.off + pei], NULL);
                    if (eid && *eid) golden_pe_add_effect(&pe_ctx, pidx, eid, 0);
                }
            }

            /* Units */
            uint32_t units_idx = jobj_get(a, p, "units");
            const JsonVal *uv = jv(a, units_idx);
            if (uv && uv->type == JT_ARR) {
                for (uint32_t ui = 0; ui < uv->len; ui++) {
                    uint32_t uo = a->elems[uv->u.off + ui];
                    const char *ukind_s = jstr(a, jobj_get(a, uo, "kind"), "chess");
                    int32_t u_uid = jint(a, jobj_get(a, uo, "uid"), 0);
                    int32_t u_row = jint(a, jobj_get(a, uo, "row"), 9);
                    int32_t u_col = jint(a, jobj_get(a, uo, "col"), 2);
                    ShDir u_dir = parse_dir(jstr(a, jobj_get(a, uo, "dir"), "RIGHT"));
                    uint32_t res_idx = jobj_get(a, uo, "resolved");
                    if (!jv(a, res_idx) || jv(a, res_idx)->type != JT_OBJ) continue;

                    uint32_t st_idx = jobj_get(a, res_idx, "stats");
                    uint32_t pr_idx = jobj_get(a, res_idx, "profile");
                    uint32_t cm_idx = jobj_get(a, res_idx, "cultMul");
                    uint32_t sk_idx = jobj_get(a, res_idx, "skill");

                    ShUnitBase ubase;
                    memset(&ubase, 0, sizeof(ubase));
                    ubase.max_hp = jnum(a, jobj_get(a, st_idx, "maxHp"), 1000.0);
                    ubase.atk = jnum(a, jobj_get(a, st_idx, "atk"), 100.0);
                    ubase.def = jnum(a, jobj_get(a, st_idx, "def"), 100.0);
                    ubase.res = jnum(a, jobj_get(a, st_idx, "res"), 0.0);
                    ubase.aspd = jnum(a, jobj_get(a, st_idx, "aspd"), 100.0);
                    ubase.bat = jnum(a, jobj_get(a, st_idx, "bat"), 1.0);
                    ubase.block_cnt = jnum(a, jobj_get(a, st_idx, "blockCnt"), 1.0);
                    ubase.cost = jnum(a, jobj_get(a, st_idx, "cost"), 10.0);
                    ubase.respawn_time = jnum(a, jobj_get(a, st_idx, "respawnTime"), 60.0);
                    ubase.sp_recovery = jnum(a, jobj_get(a, st_idx, "spRecovery"), 1.0);
                    ubase.taunt_level = jnum(a, jobj_get(a, st_idx, "tauntLevel"), 0.0);
                    ubase.mass_level = jnum(a, jobj_get(a, st_idx, "massLevel"), 0.0);
                    ubase.hp_recovery_per_sec = jnum(a, jobj_get(a, st_idx, "hpRecoveryPerSec"), 0.0);

                    ShAttackProfile uprof;
                    memset(&uprof, 0, sizeof(uprof));
                    uprof.dmg_type = (uint8_t)parse_dmg_type(jstr(a, jobj_get(a, pr_idx, "dmgType"), "phys"));
                    uprof.priority = (uint8_t)parse_priority(jstr(a, jobj_get(a, pr_idx, "priority"), NULL));
                    uprof.ranged = jbool(a, jobj_get(a, pr_idx, "ranged"), false);
                    uprof.can_hit_fly = jbool(a, jobj_get(a, pr_idx, "canHitFly"), false);
                    uprof.ground_only = jbool(a, jobj_get(a, pr_idx, "groundOnly"), false);
                    uprof.no_attack = jbool(a, jobj_get(a, pr_idx, "noAttack"), false);
                    uprof.no_attack_unless_skill = jbool(a, jobj_get(a, pr_idx, "noAttackUnlessSkill"), false);
                    uprof.all_in_range = jbool(a, jobj_get(a, pr_idx, "allInRange"), false);
                    uprof.range_aoe = jbool(a, jobj_get(a, pr_idx, "rangeAoe"), false);
                    uprof.is_heal = jbool(a, jobj_get(a, pr_idx, "isHeal"), false);
                    uprof.heal_all = jbool(a, jobj_get(a, pr_idx, "healAll"), false);
                    uprof.max_targets = jint(a, jobj_get(a, pr_idx, "maxTargets"), 1);
                    if (jbool(a, jobj_get(a, pr_idx, "hitAllBlocked"), false) && (int32_t)ubase.block_cnt > uprof.max_targets) {
                        uprof.max_targets = (int32_t)ubase.block_cnt;
                    }
                    if (uprof.max_targets < 1) uprof.max_targets = 1;
                    uprof.multi_hit = jint(a, jobj_get(a, pr_idx, "multiHit"), 1);
                    if (uprof.multi_hit < 1) uprof.multi_hit = 1;
                    uprof.dmg_mul = 1.0;
                    uprof.splash_radius = jnum(a, jobj_get(a, pr_idx, "splashRadius"), 0.0);
                    uprof.splash_mul = jnum(a, jobj_get(a, pr_idx, "splashMul"), 1.0);
                    const char *proj_s = jstr(a, jobj_get(a, pr_idx, "projectile"), "none");
                    if (proj_s && strcmp(proj_s, "none") != 0 && strcmp(proj_s, "beam") != 0 && !uprof.range_aoe) {
                        uprof.projectile_speed = SH_PROJECTILE_SPEED;
                    }
                    uprof.elem_id = -1;

                    int32_t rel_rc[SH_MAX_RANGE_CELLS * 2];
                    int32_t rel_cnt = 0;
                    uint32_t rg_idx = jobj_get(a, res_idx, "rangeGrid");
                    const JsonVal *rgv = jv(a, rg_idx);
                    if (rgv && rgv->type == JT_ARR) {
                        for (uint32_t ri = 0; ri < rgv->len && rel_cnt < SH_MAX_RANGE_CELLS; ri++) {
                            uint32_t pt = a->elems[rgv->u.off + ri];
                            const JsonVal *ptv = jv(a, pt);
                            if (ptv && ptv->type == JT_ARR && ptv->len >= 2) {
                                rel_rc[rel_cnt * 2 + 0] = jint(a, a->elems[ptv->u.off + 0], 0);
                                rel_rc[rel_cnt * 2 + 1] = jint(a, a->elems[ptv->u.off + 1], 0);
                                rel_cnt++;
                            }
                        }
                    }

                    bool is_token = (strcmp(ukind_s, "token") == 0);
                    bool ground = jbool(a, jobj_get(a, res_idx, "positionGround"), true);

                    int32_t slot = -1;
                    if (is_token) {
                        const char *tid = jstr(a, jobj_get(a, uo, "tokenId"), jstr(a, jobj_get(a, res_idx, "defId"), ""));
                        int32_t owner_uid = jint(a, jobj_get(a, uo, "ownerUid"), -1);
                        int32_t owner_slot = -1;
                        for (int32_t mi = 0; mi < unit_map_count; mi++) {
                            if (unit_pidx_val[mi] == pidx && unit_uid_val[mi] == owner_uid) {
                                owner_slot = unit_uid_to_slot[mi];
                                break;
                            }
                        }
                        ShTokenSpec tspec;
                        if (sh_token_spec_from_official_id(&tspec, tid)) {
                            bool was_no_attack = tspec.profile.no_attack;
                            tspec.base = ubase;
                            tspec.profile = uprof;
                            if (was_no_attack) tspec.profile.no_attack = true;
                            if (strcmp(tid, "token_10017_skadi2_dedant") == 0) {
                                tspec.life_sec = 30.0;
                                tspec.respawn_delay = 25.0;
                                tspec.heal_amount = 0.0;
                            } else if (strcmp(tid, "token_10041_cathy_catsld") == 0) {
                                tspec.countdown = true;
                                tspec.life_sec = 0.0;
                                tspec.uncapped_deploy = true;
                                tspec.leaves_with_owner = false;
                                tspec.persistent = true;
                            }
                            tspec.ground = ground;
                            tspec.rel_range_count = rel_cnt;
                            if (rel_cnt > 0) memcpy(tspec.rel_range_rc, rel_rc, (size_t)(rel_cnt * 2) * sizeof(int32_t));
                            slot = sh_token_spawn(&sc_ctx->kit_rt.tokens, b, owner_slot, pidx, u_row, u_col, u_dir, &tspec);
                            if (slot >= 0) {
                                /* sh_token_spawn calls sh_battle_add_ally (which transforms coords & range_keys)
                                 * then overwrites tile_r/c/x/y/dir with raw args; restore transformed field coords. */
                                const ShPlayerState *tps = &b->players[pidx];
                                int32_t fr = u_row, fc = u_col;
                                ShDir fdir = u_dir;
                                if (!tps->coords_field) {
                                    if (b->cfg.kind == SH_BATTLE_BOSS || b->cfg.kind == SH_BATTLE_HIDDEN) {
                                        if (fr >= 7) fr += SH_BOSS_ROW_OFFSET;
                                        if (tps->mirror) {
                                            fc = (SH_COLS - 1) - fc;
                                            fdir = sh_mirror_dir(fdir);
                                        }
                                    } else {
                                        fc += tps->col_offset;
                                    }
                                }
                                ShUnit *tu = &b->units[slot];
                                tu->tile_r = (int16_t)fr;
                                tu->tile_c = (int16_t)fc;
                                tu->home_r = (int16_t)fr;
                                tu->home_c = (int16_t)fc;
                                tu->x = (double)fc;
                                tu->y = (double)fr;
                                tu->dir = (uint8_t)fdir;
                            }
                        } else {
                            slot = sh_battle_add_ally(b, pidx, SH_KIND_TOKEN, u_row, u_col, u_dir, ground,
                                                      &ubase, &uprof, NULL, rel_rc, rel_cnt);
                            if (slot >= 0) b->units[slot].owner_slot = (int16_t)owner_slot;
                        }
                    } else {
                        slot = sh_battle_add_ally(b, pidx, SH_KIND_OP, u_row, u_col, u_dir, ground,
                                                  &ubase, &uprof, NULL, rel_rc, rel_cnt);
                    }
                    if (slot < 0) continue;

                    if (unit_map_count < SH_MAX_ALLIES) {
                        unit_uid_to_slot[unit_map_count] = slot;
                        unit_uid_val[unit_map_count] = u_uid;
                        unit_pidx_val[unit_map_count] = pidx;
                        unit_map_count++;
                    }

                    ShUnit *u = &b->units[slot];
                    if (sgrid && sh_grid_in_bounds(u->tile_r, u->tile_c)) {
                        u->ground = (sgrid->tiles[u->tile_r * SH_COLS + u->tile_c].height == SH_HEIGHT_LOW) &&
                                    !elevated_tiles[u->tile_r * SH_COLS + u->tile_c];
                    }
                    const char *def_id_s = jstr(a, jobj_get(a, res_idx, "defId"), "");
                    int32_t ch_idx = sh_data_find_chess(ds, def_id_s);
                    u->def_id = ch_idx >= 0 ? ch_idx : (int32_t)(fnv1a_cstr(def_id_s) & 0x7fffffffu);

                    /* Cultivation multipliers (potential already baked into resolved stats) */
                    u->cult_atk = jnum(a, jobj_get(a, cm_idx, "atk"), 1.0);
                    u->cult_def = jnum(a, jobj_get(a, cm_idx, "def"), 1.0);
                    u->cult_hp  = jnum(a, jobj_get(a, cm_idx, "hp"), 1.0);
                    sh_unit_mark_dirty(u);

                    /* Record carryState to apply right after battle start */
                    uint32_t cs_idx = jobj_get(a, uo, "carryState");
                    if (jv(a, cs_idx) && jv(a, cs_idx)->type == JT_OBJ && carry_count < SH_MAX_ALLIES) {
                        CarryPending *cp = &carries[carry_count++];
                        memset(cp, 0, sizeof(*cp));
                        cp->slot = slot;
                        uint32_t dv = jobj_get(a, cs_idx, "down");
                        uint32_t hv = jobj_get(a, cs_idx, "hpPct");
                        uint32_t sv = jobj_get(a, cs_idx, "sp");
                        if (dv != UINT32_MAX) { cp->has_down = true; cp->down = jbool(a, dv, false); }
                        if (hv != UINT32_MAX) { cp->has_hp_pct = true; cp->hp_pct = jnum(a, hv, 1.0); }
                        if (sv != UINT32_MAX) { cp->has_sp = true; cp->sp = jnum(a, sv, 0.0); }
                    }

                    if (is_token) continue;

                    /* Operator Kit (All 277 official kits via ShOpKitRegistry + ShKitRuntime) */
                    const char *char_id_s = jstr(a, jobj_get(a, res_idx, "charId"), "");
                    const char *subprof_s = jstr(a, jobj_get(a, res_idx, "subProf"), "");
                    ShSubProf subprof = sh_subprof_from_name(subprof_s);
                    bool is_elite = jbool(a, jobj_get(a, res_idx, "golden"), false);
                    int32_t tier = jint(a, jobj_get(a, res_idx, "tier"), 1);
                    int32_t potential = jint(a, jobj_get(a, res_idx, "potential"),
                                             jint(a, jobj_get(a, uo, "potential"), 1));
                    const char *mod_id_s = jstr(a, jobj_get(a, res_idx, "moduleId"),
                                                jstr(a, jobj_get(a, uo, "moduleId"), NULL));
                    int32_t mod_stage = jint(a, jobj_get(a, res_idx, "moduleStage"),
                                             (mod_id_s && *mod_id_s) ? 3 : 0);
                    const char *def_skill_id = jstr(a, jobj_get(a, res_idx, "defaultSkillId"), NULL);

                    ShBlackboard sk_bb, trait_bb, mod_bb;
                    sh_bb_init(&sk_bb);
                    sh_bb_init(&trait_bb);
                    sh_bb_init(&mod_bb);
                    fill_bb_from_json(a, jobj_get(a, res_idx, "traitBb"), &trait_bb);
                    if (mod_id_s && *mod_id_s && mod_stage > 0) {
                        const ModuleCatalogEntry *me = mod_catalog_find(&sc_ctx->mod_cat, mod_id_s);
                        if (me) {
                            mod_bb = (me->has_pot_below && potential < me->pot_min) ? me->bb_below : me->bb;
                        }
                    }
                    if (subprof_s && subprof_s[0]) {
                        int32_t ptag = 0;
                        if (strcmp(subprof_s, "geek") == 0) ptag = 1;
                        else if (strcmp(subprof_s, "phalanx") == 0) ptag = 2;
                        else if (strcmp(subprof_s, "librator") == 0) ptag = 3;
                        else if (strcmp(subprof_s, "slower") == 0) ptag = 4;
                        else if (strcmp(subprof_s, "incantationmedic") == 0) ptag = 5;
                        else if (strcmp(subprof_s, "stalker") == 0) ptag = 6;
                        else if (strcmp(subprof_s, "charger") == 0) ptag = 7;
                        else if (strcmp(subprof_s, "bearer") == 0) ptag = 8;
                        if (ptag > 0) sh_bb_set(&trait_bb, "__prof_tag", (double)ptag);
                    }

                    ShGenericSkillMeta sk_meta;
                    sh_generic_meta_init(&sk_meta);
                    const char *skill_id_s = NULL;
                    int32_t skill_idx_val = jint(a, jobj_get(a, uo, "skillIndex"), 0);
                    if (jv(a, sk_idx) && jv(a, sk_idx)->type == JT_OBJ) {
                        fill_bb_from_json(a, jobj_get(a, sk_idx, "bb"), &sk_bb);
                        skill_id_s = jstr(a, jobj_get(a, sk_idx, "id"), NULL);
                        uint32_t sidx_v = jobj_get(a, sk_idx, "index");
                        if (jv(a, sidx_v) && jv(a, sidx_v)->type == JT_NUM) {
                            skill_idx_val = jint(a, sidx_v, skill_idx_val);
                        }
                        double sp_cost = jnum(a, jobj_get(a, sk_idx, "spCost"), 0.0);
                        double init_sp = jnum(a, jobj_get(a, sk_idx, "initSp"), 0.0);
                        double dur = jnum(a, jobj_get(a, sk_idx, "duration"), 0.0);
                        int32_t max_ch = jint(a, jobj_get(a, sk_idx, "maxCharges"), 1);
                        const char *sk_type = jstr(a, jobj_get(a, sk_idx, "skillType"), "MANUAL");
                        const char *sp_type = jstr(a, jobj_get(a, sk_idx, "spType"), "time");
                        sk_meta.sp_cost = sp_cost;
                        sk_meta.init_sp = init_sp;
                        sk_meta.duration = dur;
                        sk_meta.max_charges = max_ch > 0 ? max_ch : 1;
                        if (strcmp(sk_type, "PASSIVE") == 0) sk_meta.is_passive = true;
                        if (strcmp(sp_type, "attack") == 0) sk_meta.sp_type = SH_SP_ATTACK;
                        else if (strcmp(sp_type, "hurt") == 0) sk_meta.sp_type = SH_SP_HIT;
                        else if (strcmp(sp_type, "none") == 0) sk_meta.sp_type = SH_SP_NONE;
                        else sk_meta.sp_type = SH_SP_TIME;

                        double tmpv = 0.0;
                        if (sp_cost > 0.0 && !sh_bb_get(&sk_bb, "sp_cost", &tmpv)) sh_bb_set(&sk_bb, "sp_cost", sp_cost);
                        if (!sh_bb_get(&sk_bb, "init_sp", &tmpv)) sh_bb_set(&sk_bb, "init_sp", init_sp);
                        if (!sh_bb_get(&sk_bb, "duration", &tmpv)) sh_bb_set(&sk_bb, "duration", dur);
                    } else {
                        sk_meta.is_passive = true;
                    }

                    ShBlackboard tal_bbs[SH_OPKIT_MAX_TALENTS];
                    int32_t tal_cnt = 0;
                    uint32_t tals_idx = jobj_get(a, res_idx, "talents");
                    const JsonVal *talv = jv(a, tals_idx);
                    if (talv && talv->type == JT_ARR) {
                        for (uint32_t ti = 0; ti < talv->len && tal_cnt < SH_OPKIT_MAX_TALENTS; ti++) {
                            fill_bb_from_json(a, a->elems[talv->u.off + ti], &tal_bbs[tal_cnt]);
                            tal_cnt++;
                        }
                    }

                    sh_kit_set_loadout(&sc_ctx->kit_rt, slot,
                                       char_id_s, def_id_s,
                                       skill_idx_val, skill_id_s, def_skill_id,
                                       mod_id_s, mod_stage,
                                       potential, is_elite);
                    sh_opkit_attach_unit(&sc_ctx->kit_rt, slot,
                                         char_id_s, def_id_s, subprof,
                                         &sk_bb, &trait_bb, &mod_bb,
                                         tal_cnt > 0 ? tal_bbs : NULL, tal_cnt,
                                         &sk_meta);
                    {
                        ShSkillRuntime *sk_live = sh_kit_skill_rt(&sc_ctx->kit_rt, slot);
                        if (sk_live && jv(a, sk_idx) && jv(a, sk_idx)->type == JT_OBJ) {
                            const char *sk_type_s = jstr(a, jobj_get(a, sk_idx, "skillType"), "MANUAL");
                            sk_live->manual = (strcmp(sk_type_s, "MANUAL") == 0);
                            const char *tr_s = jstr(a, jobj_get(a, sk_idx, "triggerRule"), NULL);
                            if (tr_s && sk_live->kind != SH_SK_PASSIVE && sk_live->trigger == SH_TRIG_DEFAULT) {
                                if (strcmp(tr_s, "ACTIVE_RANGE") == 0) sk_live->trigger = SH_TRIG_ACTIVE_RANGE;
                                else if (strcmp(tr_s, "SKILL_RANGE") == 0) sk_live->trigger = SH_TRIG_SKILL_RANGE;
                                else if (strcmp(tr_s, "SP_FULL") == 0 || strcmp(tr_s, "ALWAYS") == 0) sk_live->trigger = SH_TRIG_SP_FULL;
                                else if (strcmp(tr_s, "SEARCH") == 0) sk_live->trigger = SH_TRIG_SEARCH;
                                else if (strcmp(tr_s, "AUTO_RANGE") == 0) sk_live->trigger = SH_TRIG_AUTO_RANGE;
                                else if (strncmp(tr_s, "CUSTOM_RANGE", 12) == 0) sk_live->trigger = SH_TRIG_CUSTOM_RANGE;
                                else if (strcmp(tr_s, "GDGLOW_SKILL_2") == 0) sk_live->trigger = SH_TRIG_GDGLOW_SKILL_2;
                                else if (strcmp(tr_s, "AUTO_STOP") == 0) sk_live->trigger = SH_TRIG_AUTO_STOP;
                            }
                            if (!sk_live->has_range_override) {
                                uint32_t tg_idx = jobj_get(a, sk_idx, "triggerGrid");
                                const JsonVal *tgv = jv(a, tg_idx);
                                if (tgv && tgv->type == JT_ARR && tgv->len > 0) {
                                    int32_t tcnt = 0;
                                    for (uint32_t ti = 0; ti < tgv->len && tcnt < SH_MAX_RANGE_CELLS; ti++) {
                                        uint32_t pt = a->elems[tgv->u.off + ti];
                                        const JsonVal *ptv = jv(a, pt);
                                        if (ptv && ptv->type == JT_ARR && ptv->len >= 2) {
                                            sk_live->range_override_rc[tcnt * 2 + 0] = (int8_t)jint(a, a->elems[ptv->u.off + 0], 0);
                                            sk_live->range_override_rc[tcnt * 2 + 1] = (int8_t)jint(a, a->elems[ptv->u.off + 1], 0);
                                            tcnt++;
                                        }
                                    }
                                    if (tcnt > 0) {
                                        sk_live->range_override_count = tcnt;
                                        sk_live->has_range_override = true;
                                    }
                                }
                            }
                        }
                    }

                    /* Combat Systems Unit Spec (27 bonds, 136 items, 34 garrisons, 40 bands) */
                    if (sc_ctx->sys_spec.unit_spec_count < SH_MAX_ALLIES) {
                        ShCsysUnitSpec *us = &sc_ctx->sys_spec.units[sc_ctx->sys_spec.unit_spec_count++];
                        memset(us, 0, sizeof(*us));
                        us->unit_slot = slot;
                        uint64_t bmask = 0u;
                        uint32_t ub_idx = jobj_get(a, res_idx, "bonds");
                        const JsonVal *ubv = jv(a, ub_idx);
                        if (ubv && ubv->type == JT_ARR) {
                            for (uint32_t bi = 0; bi < ubv->len; bi++) {
                                int32_t bid = sh_bonds_full_id_from_name(jstr(a, a->elems[ubv->u.off + bi], NULL));
                                if (bid >= 0 && bid < (int32_t)SH_FBOND_COUNT) bmask |= SH_FBOND_BIT(bid);
                            }
                        }
                        us->bond_mask = bmask;
                        us->is_elite = is_elite;
                        us->is_ranged = !ground;
                        us->is_dollkeeper = (subprof == SH_SUBPROF_DOLLKEEPER);
                        us->tier = tier;
                        const char *base_id_s = jstr(a, jobj_get(a, res_idx, "baseId"), def_id_s);
                        us->base_chess_id = (int32_t)(fnv1a_cstr(base_id_s) & 0x7fffffffu);
                        us->inventory_uid = u_uid;
                        us->skill_rt = sh_kit_skill_rt(&sc_ctx->kit_rt, slot);
                        if (jv(a, cs_idx) && jv(a, cs_idx)->type == JT_OBJ) {
                            us->carry_down_at_start = jbool(a, jobj_get(a, cs_idx, "down"), false);
                            double hp_p = jnum(a, jobj_get(a, cs_idx, "hpPct"), 0.0);
                            us->carry_restored_hp = (hp_p > 0.0);
                        }

                        /* Equipped Items (raw item IDs directly into content_systems_full) */
                        uint32_t it_idx = jobj_get(a, uo, "items");
                        const JsonVal *itv = jv(a, it_idx);
                        if (itv && itv->type == JT_ARR) {
                            for (uint32_t ii = 0; ii < itv->len && us->item_count < SH_CSYS_MAX_UNIT_ITEMS; ii++) {
                                const char *iid = jstr(a, a->elems[itv->u.off + ii], NULL);
                                if (!iid || !*iid) continue;
                                snprintf(us->item_ids[us->item_count++], SH_CSYS_ID_LEN, "%s", iid);
                                int32_t d_iidx = sh_data_find_item(ds, iid);
                                if (d_iidx >= 0 && ds->items[d_iidx].give_bond_id[0] != '\0') {
                                    snprintf(us->give_bond_id, sizeof(us->give_bond_id), "%s", ds->items[d_iidx].give_bond_id);
                                }
                            }
                        }
                    }

                    /* Unit IN_BATTLE Garrisons (from resolved.garrisons or ShDataStore fallback) */
                    const char *gar_list[SH_DATA_MAX_CHESS_GARRISONS];
                    int32_t gar_n = 0;
                    uint32_t ug_idx = jobj_get(a, res_idx, "garrisons");
                    const JsonVal *ugv = jv(a, ug_idx);
                    if (ugv && ugv->type == JT_ARR && ugv->len > 0) {
                        for (uint32_t gi = 0; gi < ugv->len && gar_n < SH_DATA_MAX_CHESS_GARRISONS; gi++) {
                            const char *gid = jstr(a, a->elems[ugv->u.off + gi], NULL);
                            if (gid && *gid) gar_list[gar_n++] = gid;
                        }
                    } else if (ch_idx >= 0) {
                        for (int32_t gi = 0; gi < ds->chess[ch_idx].garrison_count && gar_n < SH_DATA_MAX_CHESS_GARRISONS; gi++) {
                            gar_list[gar_n++] = ds->chess[ch_idx].garrison_ids[gi];
                        }
                    }
                    for (int32_t gi = 0; gi < gar_n && sc_ctx->sys_spec.garrison_count < SH_CSYS_MAX_GARRISONS; gi++) {
                        const GarrisonCatalogEntry *ge = gar_catalog_find(&sc_ctx->gar_cat, gar_list[gi]);
                        if (!ge || !ge->in_battle) continue;
                        if (strcmp(ge->spec.effect_key, "ADD_BOND") == 0 && ge->give_garrison_id[0] != '\0') {
                            const GarrisonCatalogEntry *child = gar_catalog_find(&sc_ctx->gar_cat, ge->give_garrison_id);
                            if (child && sc_ctx->sys_spec.garrison_count + 2 <= SH_CSYS_MAX_GARRISONS) {
                                int32_t tpl_idx = sc_ctx->sys_spec.garrison_count++;
                                sc_ctx->sys_spec.garrisons[tpl_idx] = child->spec;
                                sc_ctx->sys_spec.garrisons[tpl_idx].unit_slot = slot;
                                sc_ctx->sys_spec.garrisons[tpl_idx].is_payload = true;

                                int32_t host_idx = sc_ctx->sys_spec.garrison_count++;
                                sc_ctx->sys_spec.garrisons[host_idx] = ge->spec;
                                sc_ctx->sys_spec.garrisons[host_idx].unit_slot = slot;
                                sc_ctx->sys_spec.garrisons[host_idx].grant_spec_idx = tpl_idx;
                            }
                        } else {
                            int32_t gidx = sc_ctx->sys_spec.garrison_count++;
                            sc_ctx->sys_spec.garrisons[gidx] = ge->spec;
                            sc_ctx->sys_spec.garrisons[gidx].unit_slot = slot;
                        }
                    }
                }
            }
        }
    }

    /* Install full combat systems (27 bonds, 136 items, 34 garrisons, 40 bands) */
    sh_combat_systems_full_attach(b, ds, &sc_ctx->sys_spec);

    /* Routes */
    uint32_t routes_idx = jobj_get(a, sc_idx, "routes");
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

    /* Spawns + enemy overrides (all 322 enemy/boss/regulation handlers auto-attach via sh_enemies_full) */
    uint32_t ov_idx = jobj_get(a, sc_idx, "enemyOverrides");
    uint32_t spawns_idx = jobj_get(a, sc_idx, "spawns");
    const JsonVal *spv = jv(a, spawns_idx);

    if (spv && spv->type == JT_ARR) {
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
            const char *owner_pid = jstr(a, jobj_get(a, sp, "ownerPlayerId"), NULL);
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
            uint32_t pos_idx = jobj_get(a, sp, "pos");
            const JsonVal *posv = jv(a, pos_idx);
            if (posv && posv->type == JT_ARR && posv->len >= 2) {
                sy = jnum(a, a->elems[posv->u.off + 0], sy);
                sx = jnum(a, a->elems[posv->u.off + 1], sx);
            }
            if (sx < (double)rect.c0 - 0.5) sx = (double)rect.c0 - 0.5;
            if (sx > (double)rect.c1 + 0.5) sx = (double)rect.c1 + 0.5;
            if (sy < (double)rect.r0 - 0.5) sy = (double)rect.r0 - 0.5;
            if (sy > (double)rect.r1 + 0.5) sy = (double)rect.r1 + 0.5;

            int32_t p_owner = owner_pid ? find_player_idx(player_ids, player_count, owner_pid)
                                        : ((player_count > 1 && sx >= 11.0) ? 1 : 0);

            /* Explicit countInTotal override if present */
            uint32_t cit_idx = jobj_get(a, sp, "countInTotal");
            bool precounted = (jv(a, cit_idx) && jv(a, cit_idx)->type == JT_BOOL)
                                  ? jbool(a, cit_idx, true)
                                  : (!(ed && ed->not_count_in_total) && !is_tag_boss && !is_tag_part);

            /* Per-wave enemy stat overrides */
            uint32_t eov = jobj_get(a, ov_idx, ekey);
            bool has_eov = (jv(a, eov) && jv(a, eov)->type == JT_OBJ);

            for (int32_t c = 0; c < cnt; c++) {
                ShSpawnEntry se;
                memset(&se, 0, sizeof(se));
                se.time = base_time + (double)c * interval;
                se.player_idx = p_owner;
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

                if (is_tag_boss && bcfg.has_shared_boss && bcfg.shared_boss_max_hp > 0.0) {
                    se.base.max_hp = bcfg.shared_boss_max_hp;
                }

                if (route_count > 0) se.route = compiled_routes[ridx];
                sh_battle_add_spawn(b, &se);
            }
        }
    }

    /* Start battle & apply playerEffects + unite carryState if present */
    if (pe_ctx.any_active) {
        sh_hooks_on(&sc_ctx->bus, SH_HOOK_ENEMY_SPAWN, golden_pe_on_spawn, &pe_ctx, 10, -1, false);
    }
    sh_battle_start(b);
    if (pe_ctx.any_active) {
        golden_pe_apply_start(b, &sc_ctx->bus, &pe_ctx);
    }
    for (int32_t ci = 0; ci < carry_count; ci++) {
        CarryPending *cp = &carries[ci];
        if (cp->slot < 0 || cp->slot >= b->unit_count) continue;
        ShUnit *u = &b->units[cp->slot];
        if (cp->has_down && cp->down) {
            u->hp = 0.0;
            u->alive = false;
            u->deployed = false;
            if (u->kind == SH_KIND_OP) {
                u->has_body = true;
                u->body_r = u->home_r;
                u->body_c = u->home_c;
                b->down_op_count++;
                const ShUnitBase *ub = sh_unit_base_ro(b, u);
                u->respawn_at = ub ? ub->respawn_time : 60.0;
            }
            if (sh_grid_in_bounds(u->tile_r, u->tile_c) && b->occ[u->tile_r * SH_COLS + u->tile_c] == u->slot) {
                b->occ[u->tile_r * SH_COLS + u->tile_c] = -1;
            }
            b->block_zone_dirty = true;
        } else if (cp->has_hp_pct && u->alive) {
            const ShUnitStats *st = sh_unit_stats_fast(b, u);
            u->hp = fmax(1.0, st->max_hp * cp->hp_pct);
        }
        if (cp->has_sp) {
            ShSkillRuntime *srt = sh_kit_skill_rt(&sc_ctx->kit_rt, cp->slot);
            if (srt) srt->sp = cp->sp;
        }
    }

    /* Step battle to completion in pure C23 */
    double eff_cap = (cap > 0.0) ? cap : 1e9;
    int32_t ticks = 0;
    const int32_t HARD_TICK_CAP = 30 * 3600;
    while (!b->finished && ticks < HARD_TICK_CAP) {
        if (b->time >= eff_cap - 1e-9) {
            b->reason = SH_END_FORCED;
            b->finished = true;
            break;
        }
        sh_battle_advance(b, 1);
        ticks++;
    }

    ShBattleResult res = sh_battle_result(b);
    rep->elapsed_ms = now_ms() - t0;

    rep->act_reason = res.reason;
    rep->act_ticks = ticks;
    rep->act_killed = res.killed;
    rep->act_total = res.total;
    rep->act_leaked = res.leaked_count;
    rep->act_boss_hp = bcfg.has_shared_boss ? (int64_t)llround(res.shared_boss_hp) : -1;
    rep->act_dmg = (int64_t)llround(res.total_ally_dmg);
    rep->act_heal = (int64_t)llround(res.total_ally_heal);

    /* Compare against expected golden digest */
    uint32_t exp_idx = jobj_get(a, sc_idx, "expected");
    rep->exp_reason = (uint8_t)parse_end_reason(jstr(a, jobj_get(a, exp_idx, "reason"), "cleared"));
    rep->exp_ticks = jint(a, jobj_get(a, exp_idx, "ticks"), 0);
    rep->exp_killed = jint(a, jobj_get(a, exp_idx, "killed"), 0);
    rep->exp_total = jint(a, jobj_get(a, exp_idx, "total"), 0);
    rep->exp_leaked = jint(a, jobj_get(a, exp_idx, "leaked"), 0);
    rep->exp_boss_hp = (int64_t)llround(jnum(a, jobj_get(a, exp_idx, "bossHpLeft"), -1.0));
    rep->exp_dmg = (int64_t)llround(jnum(a, jobj_get(a, exp_idx, "totalDmg"), 0.0));
    rep->exp_heal = (int64_t)llround(jnum(a, jobj_get(a, exp_idx, "totalHeal"), 0.0));

    /* Per-unit comparison (kills, dmg, alive) */
    uint32_t exp_units_idx = jobj_get(a, exp_idx, "units");
    const JsonVal *euv = jv(a, exp_units_idx);
    double sum_abs_udmg = 0.0, sum_exp_udmg = 0.0;
    if (euv && euv->type == JT_ARR) {
        rep->unit_count_exp = (int32_t)euv->len;
        for (uint32_t ui = 0; ui < euv->len; ui++) {
            uint32_t eu = a->elems[euv->u.off + ui];
            int32_t ref_uid = jint(a, jobj_get(a, eu, "ref"), -1);
            if (ref_uid < 0) continue; /* battle-spawned summons (~n) */
            const char *ep = jstr(a, jobj_get(a, eu, "player"), "p1");
            int32_t epidx = find_player_idx(player_ids, player_count, ep);
            int32_t slot = -1;
            for (int32_t mi = 0; mi < unit_map_count; mi++) {
                if (unit_pidx_val[mi] == epidx && unit_uid_val[mi] == ref_uid) {
                    slot = unit_uid_to_slot[mi];
                    break;
                }
            }
            if (slot < 0 || slot >= b->unit_count) continue;
            const ShUnit *u = &b->units[slot];
            int32_t exp_alive = jint(a, jobj_get(a, eu, "alive"), 0);
            int32_t exp_kills = jint(a, jobj_get(a, eu, "kills"), 0);
            double exp_udmg = jnum(a, jobj_get(a, eu, "dmg"), 0.0);
            if ((u->alive ? 1 : 0) != exp_alive) rep->unit_alive_mismatches++;
            rep->unit_kills_diff += abs(u->stat_kills - exp_kills);
            sum_abs_udmg += fabs(llround(u->stat_dmg) - exp_udmg);
            sum_exp_udmg += fabs(exp_udmg);
            if (g_dump_units) {
                const char *edef = jstr(a, jobj_get(a, eu, "def"), "?");
                double exp_uheal = jnum(a, jobj_get(a, eu, "heal"), 0.0);
                double exp_utaken = jnum(a, jobj_get(a, eu, "taken"), 0.0);
                int32_t exp_uatk = jint(a, jobj_get(a, eu, "attacks"), 0);
                int32_t exp_ucast = jint(a, jobj_get(a, eu, "casts"), -1);
                ShSkillRuntime *srt = sh_kit_skill_rt(&sc_ctx->kit_rt, slot);
                int32_t act_cast = srt ? (int32_t)srt->activations : -1;
                printf("    [%s u%02d %-18s] alive:%d->%d k:%2d->%-2d dmg:%7.0f->%-7.0f heal:%6.0f->%-6.0f tkn:%6.0f->%-6.0f atk:%3d->%-3d cast:%2d->%-2d\n",
                       ep, ref_uid, edef, exp_alive, u->alive ? 1 : 0,
                       exp_kills, u->stat_kills,
                       exp_udmg, u->stat_dmg,
                       exp_uheal, u->stat_heal,
                       exp_utaken, u->stat_taken,
                       exp_uatk, u->stat_attacks,
                       exp_ucast, act_cast);
            }
        }
    }
    rep->unit_dmg_rel_err = (sum_exp_udmg > 0.0) ? (sum_abs_udmg / sum_exp_udmg) : 0.0;

    /* Classification */
    bool boss_exact = (rep->exp_boss_hp == rep->act_boss_hp);
    bool exact = (rep->exp_ticks == rep->act_ticks) &&
                 (rep->exp_killed == rep->act_killed) &&
                 (rep->exp_leaked == rep->act_leaked) &&
                 (rep->exp_reason == rep->act_reason) &&
                 boss_exact &&
                 (rep->exp_dmg == rep->act_dmg);
    bool outcome_match = (rep->exp_killed == rep->act_killed) &&
                         (rep->exp_leaked == rep->act_leaked) &&
                         (rep->exp_reason == rep->act_reason);
    double dmg_rel = (rep->exp_dmg > 0)
                         ? fabs((double)(rep->act_dmg - rep->exp_dmg)) / (double)rep->exp_dmg
                         : (rep->act_dmg == 0 ? 0.0 : 1.0);
    bool close = (dmg_rel <= 0.05);

    if (exact) rep->grade = GRADE_EXACT;
    else if (outcome_match) rep->grade = GRADE_OUTCOME_MATCH;
    else if (close) rep->grade = GRADE_CLOSE;
    else rep->grade = GRADE_DIFF;

    /* Diff severity score for Top-15 ranking */
    double kill_err = (rep->exp_total > 0)
                          ? fabs((double)(rep->act_killed - rep->exp_killed)) / (double)rep->exp_total
                          : fabs((double)(rep->act_killed - rep->exp_killed));
    double leak_err = (rep->exp_total > 0)
                          ? fabs((double)(rep->act_leaked - rep->exp_leaked)) / (double)rep->exp_total
                          : fabs((double)(rep->act_leaked - rep->exp_leaked));
    double tick_err = (rep->exp_ticks > 0)
                          ? fabs((double)(rep->act_ticks - rep->exp_ticks)) / (double)rep->exp_ticks
                          : 0.0;
    double boss_err = (rep->exp_boss_hp > 0 && rep->act_boss_hp >= 0)
                          ? fabs((double)(rep->act_boss_hp - rep->exp_boss_hp)) / fmax(1.0, (double)bcfg.shared_boss_max_hp)
                          : 0.0;
    rep->diff_score = kill_err * 3.0 + leak_err * 2.5 + fmin(dmg_rel, 5.0) * 1.5 + tick_err * 0.5 + boss_err * 4.0 +
                      (rep->exp_reason != rep->act_reason ? 1.0 : 0.0);

    /* Root-cause tag for diagnostic summary */
    if (exact) {
        snprintf(rep->root_cause, sizeof(rep->root_cause), "exact");
    } else if (rep->exp_total != rep->act_total) {
        snprintf(rep->root_cause, sizeof(rep->root_cause), "spawn_total_mismatch");
    } else if (kind == SH_BATTLE_BOSS || kind == SH_BATTLE_HIDDEN) {
        snprintf(rep->root_cause, sizeof(rep->root_cause), "boss_mechanics_and_pool");
    } else if (kind == SH_BATTLE_UNITE) {
        snprintf(rep->root_cause, sizeof(rep->root_cause), "unite_carry_and_routes");
    } else if (outcome_match) {
        snprintf(rep->root_cause, sizeof(rep->root_cause), "timing_or_dps_delta");
    } else if (rep->act_killed < rep->exp_killed && rep->act_dmg < rep->exp_dmg) {
        snprintf(rep->root_cause, sizeof(rep->root_cause), "lower_dps_kits_bonds_items");
    } else if (rep->act_killed > rep->exp_killed && rep->act_dmg >= rep->exp_dmg) {
        snprintf(rep->root_cause, sizeof(rep->root_cause), "higher_dps_or_missing_enemy_ab");
    } else {
        snprintf(rep->root_cause, sizeof(rep->root_cause), "kit_enemy_skill_divergence");
    }

    if (verbose) {
        static const char *GRADE_STR[4] = { "EXACT", "OUTCOME", "CLOSE", "DIFF" };
        printf("  [%-7s] %-24s exp=(%s t=%d k=%d/%d l=%d dmg=%lld boss=%lld) act=(%s t=%d k=%d/%d l=%d dmg=%lld boss=%lld) uAliveDiff=%d uKillDiff=%d (%.2f ms)\n",
               GRADE_STR[rep->grade], rep->id,
               end_reason_name(rep->exp_reason), rep->exp_ticks, rep->exp_killed, rep->exp_total, rep->exp_leaked,
               (long long)rep->exp_dmg, (long long)rep->exp_boss_hp,
               end_reason_name(rep->act_reason), rep->act_ticks, rep->act_killed, rep->act_total, rep->act_leaked,
               (long long)rep->act_dmg, (long long)rep->act_boss_hp,
               rep->unit_alive_mismatches, rep->unit_kills_diff, rep->elapsed_ms);
    }

    /* Clean up per-battle resources */
    sh_combat_systems_full_detach(&sc_ctx->sys_ctx);
    sh_enemies_full_detach(&sc_ctx->enemy_full);
    sh_kit_runtime_uninstall(&sc_ctx->kit_rt);
    sh_devices_uninstall(&sc_ctx->dm);
    sh_hooks_destroy(&sc_ctx->bus);
    sh_battle_destroy(b);
    return true;
}

/* =========================================================================
 * Family Filter & Sorting Helpers
 * ========================================================================= */

static bool family_selected(const char *filter, const char *family) {
    if (!filter || !*filter) return true;
    const char *p = filter;
    size_t flen = strlen(family);
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == flen && strncmp(p, family, len) == 0) return true;
        if (!comma) break;
        p = comma + 1;
    }
    return false;
}

static int cmp_report_desc(const void *a, const void *b) {
    const ScenarioReport *ra = (const ScenarioReport *)a;
    const ScenarioReport *rb = (const ScenarioReport *)b;
    if (rb->diff_score > ra->diff_score) return 1;
    if (rb->diff_score < ra->diff_score) return -1;
    return strcmp(ra->id, rb->id);
}

/* =========================================================================
 * Main Entry Point
 * ========================================================================= */

int main(int argc, char **argv) {
    const char *data_dir = getenv("SP_DATA_DIR");
    const char *specs_path = getenv("GOLDEN_SPECS_JSON");
    const char *specs_dir = getenv("GOLDEN_SPECS_DIR");
    char specs_buf[512];
    if ((!specs_path || !*specs_path) && specs_dir && *specs_dir) {
        snprintf(specs_buf, sizeof(specs_buf), "%s/sh_golden_specs.json", specs_dir);
        specs_path = specs_buf;
    }
    if (!specs_path || !*specs_path) specs_path = "/tmp/sh_golden_specs.json";
    if (!data_dir || !*data_dir) data_dir = "../Stronghold-Protocol/data";

    const char *family_filter = NULL;
    const char *scenario_filter = NULL;
    bool fast_only = false;
    bool verbose = false;
    bool fail_on_diff = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--family") == 0 && i + 1 < argc) family_filter = argv[++i];
        else if (strcmp(argv[i], "--scenario") == 0 && i + 1 < argc) scenario_filter = argv[++i];
        else if (strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) data_dir = argv[++i];
        else if (strcmp(argv[i], "--specs") == 0 && i + 1 < argc) specs_path = argv[++i];
        else if (strcmp(argv[i], "--fast") == 0) fast_only = true;
        else if (strcmp(argv[i], "--verbose") == 0) verbose = true;
        else if (strcmp(argv[i], "--units") == 0) g_dump_units = true;
        else if (strcmp(argv[i], "--fail-on-diff") == 0 || strcmp(argv[i], "--strict") == 0) fail_on_diff = true;
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: test_golden_c [--family <list>] [--scenario <substr>] [--fast] [--verbose] [--fail-on-diff|--strict] [--data-dir <dir>] [--specs <json>]\n");
            return 0;
        }
    }

    double t_load0 = now_ms();
    ShDataStore *ds = sh_data_load_dir(data_dir);
    if (!ds) {
        fprintf(stderr, "ERROR: Failed to load ShDataStore from SP_DATA_DIR=%s\n", data_dir);
        return 2;
    }
    double data_ms = now_ms() - t_load0;

    double t_json0 = now_ms();
    JsonArena arena;
    uint32_t root = UINT32_MAX;
    if (!json_load_file(specs_path, &arena, &root)) {
        fprintf(stderr, "ERROR: Failed to load golden specs JSON from %s\n", specs_path);
        fprintf(stderr, "Generate it once with: SP_ROOT=<path> node test/golden/export_specs.mjs\n");
        sh_data_destroy(ds);
        return 2;
    }
    double json_ms = now_ms() - t_json0;

    uint32_t sc_arr_idx = jobj_get(&arena, root, "scenarios");
    const JsonVal *scv = jv(&arena, sc_arr_idx);
    if (!scv || scv->type != JT_ARR) {
        fprintf(stderr, "ERROR: Invalid specs JSON (missing scenarios array)\n");
        ja_free(&arena);
        sh_data_destroy(ds);
        return 2;
    }

    int32_t total_specs = (int32_t)scv->len;
    ScenarioReport *reports = (ScenarioReport *)calloc((size_t)(total_specs + 1), sizeof(ScenarioReport));
    RunnerScratch *scratch = (RunnerScratch *)calloc(1, sizeof(RunnerScratch));
    GridCache *gcache = (GridCache *)calloc(1, sizeof(GridCache));
    if (!reports || !scratch || !gcache) {
        fprintf(stderr, "ERROR: Out of memory\n");
        free(reports);
        free(scratch);
        free(gcache);
        ja_free(&arena);
        sh_data_destroy(ds);
        return 2;
    }

    sh_opkit_registry_init(&scratch->opkit_reg);
    sh_opkits_register_all(&scratch->opkit_reg);
    gar_catalog_load(&scratch->gar_cat, data_dir);
    mod_catalog_load(&scratch->mod_cat, data_dir);

    printf("=== Pure-C23 Standalone Golden Corpus Runner (Full 1:1 Modules) ===\n");
    printf("  Data loaded: %d stages, %d enemies, %d chess, %d items, %d bands, %d bosses, %d garrisons (%.1f ms)\n",
           ds->stage_count, ds->enemy_count, ds->chess_count, ds->item_count, ds->band_count, ds->boss_count,
           scratch->gar_cat.count, data_ms);
    printf("  Specs loaded: %d battle scenarios from %s (%.1f ms) | OpKits: %d | Enemies: %d | Bonds/Items/Gar/Bands: %d/%d/%d/%d\n",
           total_specs, specs_path, json_ms,
           sh_opkit_count(&scratch->opkit_reg),
           sh_enemies_full_registered_count(),
           sh_bonds_full_registered_count(),
           sh_items_full_registered_count(),
           sh_garrisons_full_registered_count(),
           sh_bands_full_registered_count());

    FamilyStats fam_stats[16];
    int32_t fam_count = 0;
    int32_t ran = 0;

    double t_run0 = now_ms();
    for (uint32_t i = 0; i < scv->len; i++) {
        uint32_t snode = arena.elems[scv->u.off + i];
        const char *fam = jstr(&arena, jobj_get(&arena, snode, "family"), "unknown");
        const char *sid = jstr(&arena, jobj_get(&arena, snode, "id"), "");
        bool is_fast = jbool(&arena, jobj_get(&arena, snode, "fast"), false);

        if (!family_selected(family_filter, fam)) continue;
        if (scenario_filter && *scenario_filter && !strstr(sid, scenario_filter)) continue;
        if (fast_only && !is_fast) continue;

        ScenarioReport *rep = &reports[ran];
        if (!run_one_scenario(ds, gcache, scratch, &arena, snode, verbose, rep)) continue;
        ran++;

        int32_t fi = -1;
        for (int32_t k = 0; k < fam_count; k++) {
            if (strcmp(fam_stats[k].name, fam) == 0) { fi = k; break; }
        }
        if (fi < 0 && fam_count < 16) {
            fi = fam_count++;
            memset(&fam_stats[fi], 0, sizeof(FamilyStats));
            snprintf(fam_stats[fi].name, sizeof(fam_stats[fi].name), "%s", fam);
        }
        if (fi >= 0) {
            fam_stats[fi].total++;
            fam_stats[fi].elapsed_ms += rep->elapsed_ms;
            if (rep->grade == GRADE_EXACT) fam_stats[fi].exact++;
            else if (rep->grade == GRADE_OUTCOME_MATCH) fam_stats[fi].outcome_match++;
            else if (rep->grade == GRADE_CLOSE) fam_stats[fi].close++;
            else fam_stats[fi].diff++;
        }
    }
    double total_run_ms = now_ms() - t_run0;

    /* Per-family scoreboard */
    printf("\n--- Per-Family Baseline Scoreboard ---\n");
    printf("%-10s %6s %7s %13s %7s %7s %10s %11s\n",
           "Family", "Total", "EXACT", "OUTCOME_MATCH", "CLOSE", "DIFF", "Time(ms)", "Battles/s");
    int32_t sum_tot = 0, sum_ex = 0, sum_om = 0, sum_cl = 0, sum_df = 0;
    for (int32_t k = 0; k < fam_count; k++) {
        FamilyStats *fs = &fam_stats[k];
        double bps = (fs->elapsed_ms > 0.0) ? ((double)fs->total * 1000.0 / fs->elapsed_ms) : 0.0;
        printf("%-10s %6d %7d %13d %7d %7d %10.2f %11.1f\n",
               fs->name, fs->total, fs->exact, fs->outcome_match, fs->close, fs->diff, fs->elapsed_ms, bps);
        sum_tot += fs->total;
        sum_ex += fs->exact;
        sum_om += fs->outcome_match;
        sum_cl += fs->close;
        sum_df += fs->diff;
    }
    double tot_bps = (total_run_ms > 0.0) ? ((double)sum_tot * 1000.0 / total_run_ms) : 0.0;
    printf("%-10s %6d %7d %13d %7d %7d %10.2f %11.1f\n",
           "TOTAL", sum_tot, sum_ex, sum_om, sum_cl, sum_df, total_run_ms, tot_bps);

    /* Root-cause breakdown */
    typedef struct CauseCount {
        char name[48];
        int32_t count;
    } CauseCount;
    CauseCount causes[16];
    int32_t cause_n = 0;
    for (int32_t i = 0; i < ran; i++) {
        if (reports[i].grade == GRADE_EXACT) continue;
        int32_t ci = -1;
        for (int32_t j = 0; j < cause_n; j++) {
            if (strcmp(causes[j].name, reports[i].root_cause) == 0) { ci = j; break; }
        }
        if (ci < 0 && cause_n < 16) {
            ci = cause_n++;
            snprintf(causes[ci].name, sizeof(causes[ci].name), "%s", reports[i].root_cause);
            causes[ci].count = 0;
        }
        if (ci >= 0) causes[ci].count++;
    }
    if (cause_n > 0) {
        printf("\n--- Diff Root-Cause Categories ---\n");
        for (int32_t i = 0; i < cause_n; i++) {
            printf("  %-32s : %d scenario(s)\n", causes[i].name, causes[i].count);
        }
    }

    /* Top 15 largest diffs */
    if (ran > 0 && sum_ex < ran) {
        qsort(reports, (size_t)ran, sizeof(ScenarioReport), cmp_report_desc);
        int32_t top_n = ran < 15 ? ran : 15;
        printf("\n--- Top %d Largest Diffs ---\n", top_n);
        for (int32_t i = 0; i < top_n; i++) {
            ScenarioReport *r = &reports[i];
            if (r->grade == GRADE_EXACT) break;
            printf("  %2d. %-24s [%-8s] score=%5.2f | ticks:%5d->%-5d | k/t:%3d/%-3d->%3d/%-3d | leak:%3d->%-3d | dmg:%9lld->%-9lld | bossHp:%8lld->%-8lld | %s\n",
                   i + 1, r->id, r->family, r->diff_score,
                   r->exp_ticks, r->act_ticks,
                   r->exp_killed, r->exp_total, r->act_killed, r->act_total,
                   r->exp_leaked, r->act_leaked,
                   (long long)r->exp_dmg, (long long)r->act_dmg,
                   (long long)r->exp_boss_hp, (long long)r->act_boss_hp,
                   r->root_cause);
        }
    }

    int exit_code = (fail_on_diff && sum_ex < sum_tot) ? 1 : 0;

    grid_cache_free(gcache);
    free(gcache);
    free(scratch);
    free(reports);
    ja_free(&arena);
    sh_data_destroy(ds);
    return exit_code;
}
