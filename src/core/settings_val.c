#define _GNU_SOURCE

#include "stronghold/sh_settings.h"

#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

/* =========================================================================
 * Lightweight Dynamic Buffer & JSON Helpers
 * ========================================================================= */

typedef struct SStrBuf {
    char  *data;
    size_t len;
    size_t cap;
    bool   oom;
} SStrBuf;

static void ssb_free(SStrBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static bool ssb_reserve(SStrBuf *b, size_t add) {
    if (b->oom) return false;
    if (b->len + add + 1u <= b->cap) return true;
    size_t ncap = b->cap ? b->cap * 2u : 512u;
    while (ncap < b->len + add + 1u) ncap *= 2u;
    char *p = (char *)realloc(b->data, ncap);
    if (!p) { b->oom = true; return false; }
    b->data = p;
    b->cap = ncap;
    return true;
}

static void ssb_append(SStrBuf *b, const char *s, size_t n) {
    if (!ssb_reserve(b, n)) return;
    if (n > 0) memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void ssb_lit(SStrBuf *b, const char *s) { ssb_append(b, s, strlen(s)); }
static void ssb_char(SStrBuf *b, char c) { ssb_append(b, &c, 1u); }

static void ssb_i64(SStrBuf *b, int64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%lld", (long long)v);
    if (n > 0) ssb_append(b, tmp, (size_t)n);
}

static void ssb_json_str(SStrBuf *b, const char *s) {
    ssb_char(b, '"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            unsigned char c = *p;
            if (c == '"') ssb_lit(b, "\\\"");
            else if (c == '\\') ssb_lit(b, "\\\\");
            else if (c == '\n') ssb_lit(b, "\\n");
            else if (c == '\r') ssb_lit(b, "\\r");
            else if (c == '\t') ssb_lit(b, "\\t");
            else if (c < 0x20u) {
                char e[8];
                snprintf(e, sizeof(e), "\\u%04x", (unsigned)c);
                ssb_lit(b, e);
            } else {
                ssb_char(b, (char)c);
            }
        }
    }
    ssb_char(b, '"');
}

static bool is_valid_id(const char *s) {
    if (!s || !s[0]) return false;
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++, n++) {
        unsigned char c = *p;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.' || c == ':')) {
            return false;
        }
        if (n >= 64u) return false;
    }
    return n > 0u;
}

static bool is_valid_skin_id(const char *s) {
    if (!s || !s[0]) return false;
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++, n++) {
        unsigned char c = *p;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.' || c == '@' || c == '#' || c == '+')) {
            return false;
        }
        if (n >= 64u) return false;
    }
    return n > 0u;
}

static size_t sjs_skip_ws(const uint8_t *s, size_t len, size_t p) {
    while (p < len && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) p++;
    return p;
}

static size_t sjs_skip_val(const uint8_t *s, size_t len, size_t p) {
    p = sjs_skip_ws(s, len, p);
    if (p >= len) return SIZE_MAX;
    if (s[p] == '"') {
        p++;
        while (p < len) {
            if (s[p] == '\\') { p += 2u; continue; }
            if (s[p] == '"') return p + 1u;
            p++;
        }
        return SIZE_MAX;
    }
    if (s[p] == '{' || s[p] == '[') {
        uint8_t open = s[p], close = (open == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (p < len && depth > 0) {
            if (s[p] == '"') {
                p = sjs_skip_val(s, len, p);
                if (p == SIZE_MAX) return SIZE_MAX;
                continue;
            }
            if (s[p] == open) depth++;
            else if (s[p] == close) depth--;
            p++;
        }
        return (depth == 0) ? p : SIZE_MAX;
    }
    while (p < len && s[p] != ',' && s[p] != '}' && s[p] != ']' &&
           s[p] != ' ' && s[p] != '\t' && s[p] != '\r' && s[p] != '\n') p++;
    return p;
}

static bool sjs_read_str(const uint8_t *s, size_t len, size_t p, char *out, size_t cap, size_t *out_end) {
    p = sjs_skip_ws(s, len, p);
    if (p >= len || s[p] != '"') return false;
    p++;
    size_t o = 0;
    while (p < len) {
        if (s[p] == '"') {
            if (out && cap > 0) out[o < cap ? o : cap - 1u] = '\0';
            if (out_end) *out_end = p + 1u;
            return true;
        }
        if (s[p] == '\\' && p + 1u < len) {
            p++;
            char c = (char)s[p];
            if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t';
            if (out && o + 1u < cap) out[o++] = c;
            p++;
            continue;
        }
        if (out && o + 1u < cap) out[o++] = (char)s[p];
        p++;
    }
    return false;
}

static bool sjs_parse_int(const uint8_t *v, size_t vl, int64_t *out) {
    if (!v || vl == 0u || vl > 24u) return false;
    char tmp[32];
    memcpy(tmp, v, vl);
    tmp[vl] = '\0';
    char *end = NULL;
    if (tmp[0] == '\0' || (!isdigit((unsigned char)tmp[0]) && tmp[0] != '-')) return false;
    long long val = strtoll(tmp, &end, 10);
    if (!end || *end != '\0') return false;
    *out = (int64_t)val;
    return true;
}

static bool sjs_find_key(const uint8_t *obj, size_t len, const char *key,
                         const uint8_t **out_val, size_t *out_vlen) {
    size_t p = sjs_skip_ws(obj, len, 0);
    if (p >= len || obj[p] != '{') return false;
    p = sjs_skip_ws(obj, len, p + 1u);
    while (p < len && obj[p] != '}') {
        char kbuf[96];
        size_t ke = 0;
        if (!sjs_read_str(obj, len, p, kbuf, sizeof(kbuf), &ke)) return false;
        p = sjs_skip_ws(obj, len, ke);
        if (p >= len || obj[p] != ':') return false;
        p = sjs_skip_ws(obj, len, p + 1u);
        size_t ve = sjs_skip_val(obj, len, p);
        if (ve == SIZE_MAX) return false;
        if (strcmp(kbuf, key) == 0) {
            *out_val = obj + p;
            *out_vlen = ve - p;
            return true;
        }
        p = sjs_skip_ws(obj, len, ve);
        if (p < len && obj[p] == ',') p = sjs_skip_ws(obj, len, p + 1u);
    }
    return false;
}

static uint8_t *s_read_file(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0 || sz > 32 * 1024 * 1024) { fclose(fp); return NULL; }
    rewind(fp);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(fp); return NULL; }
    size_t got = (sz > 0) ? fread(buf, 1u, (size_t)sz, fp) : 0u;
    fclose(fp);
    if (got != (size_t)sz) { free(buf); return NULL; }
    buf[sz] = 0u;
    if (out_len) *out_len = (size_t)sz;
    return buf;
}

/* =========================================================================
 * Settings Catalog Data Structures
 * ========================================================================= */

#define SH_SET_MAX_SKILLS  4u
#define SH_SET_MAX_MODULES 8u
#define SH_SET_MAX_DIY_SLOTS 16u

typedef struct ShSetChess {
    char    chess_id[48];
    char    base_id[48];
    char    golden_id[48];
    char    char_id[48];
    bool    is_golden;
    bool    visible;
    bool    is_hidden;
    bool    is_diy;
    bool    is_normal_type; /* chessType == "NORMAL" (droppable for notOwned) */
    int8_t  default_skill;
    uint8_t skill_count;
    int8_t  skills[SH_SET_MAX_SKILLS];
    uint8_t module_count;
    char    modules[SH_SET_MAX_MODULES][48];
    char    default_module[48];
} ShSetChess;

typedef struct ShSetDiySlot {
    char    slot_id[48];
    uint8_t tier; /* 5 or 6 */
} ShSetDiySlot;

typedef struct ShSetDiyProto {
    char    char_id[48];
    uint8_t tier;
    int8_t  locked_skill;
    char    locked_equip[48]; /* "" -> null */
} ShSetDiyProto;

typedef struct ShStrSet {
    char  **items;
    size_t  count;
    size_t  cap;
} ShStrSet;

struct ShSettingsCatalog {
    ShSetChess    *chess;
    size_t         chess_cnt;
    size_t         chess_cap;

    ShSetDiySlot   diy_slots[SH_SET_MAX_DIY_SLOTS];
    size_t         diy_slot_cnt;

    ShSetDiyProto *diy_protos;
    size_t         diy_proto_cnt;
    size_t         diy_proto_cap;

    ShStrSet       owned_pool;
    ShStrSet       excluded_pool;
    ShStrSet       diy_operators;
    ShStrSet       cultivation_chars;
    ShStrSet       card_chars;
};

static int cmp_str_ptr(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void strset_free(ShStrSet *ss) {
    for (size_t i = 0; i < ss->count; i++) free(ss->items[i]);
    free(ss->items);
    memset(ss, 0, sizeof(*ss));
}

static bool strset_has(const ShStrSet *ss, const char *s) {
    if (!ss || !s || !ss->count) return false;
    for (size_t i = 0; i < ss->count; i++) {
        if (strcmp(ss->items[i], s) == 0) return true;
    }
    return false;
}

static void strset_add(ShStrSet *ss, const char *s) {
    if (!s || !s[0] || strset_has(ss, s)) return;
    if (ss->count == ss->cap) {
        size_t ncap = ss->cap ? ss->cap * 2u : 64u;
        char **ni = (char **)realloc(ss->items, ncap * sizeof(char *));
        if (!ni) return;
        ss->items = ni;
        ss->cap = ncap;
    }
    ss->items[ss->count++] = strdup(s);
}

static const ShSetChess *find_chess(const ShSettingsCatalog *cat, const char *id) {
    if (!cat || !id || !id[0]) return NULL;
    for (size_t i = 0; i < cat->chess_cnt; i++) {
        if (strcmp(cat->chess[i].chess_id, id) == 0) return &cat->chess[i];
    }
    return NULL;
}

static void parse_chess_json(ShSettingsCatalog *cat, const char *path) {
    size_t len = 0;
    uint8_t *raw = s_read_file(path, &len);
    if (!raw) return;
    size_t p = sjs_skip_ws(raw, len, 0);
    if (p < len && raw[p] == '{') {
        p = sjs_skip_ws(raw, len, p + 1u);
        while (p < len && raw[p] != '}') {
            char cid[48] = "";
            size_t ke = 0;
            if (!sjs_read_str(raw, len, p, cid, sizeof(cid), &ke)) break;
            p = sjs_skip_ws(raw, len, ke);
            if (p >= len || raw[p] != ':') break;
            p = sjs_skip_ws(raw, len, p + 1u);
            size_t ve = sjs_skip_val(raw, len, p);
            if (ve == SIZE_MAX) break;
            const uint8_t *obj = raw + p;
            size_t olen = ve - p;

            if (cat->chess_cnt == cat->chess_cap) {
                size_t ncap = cat->chess_cap ? cat->chess_cap * 2u : 256u;
                ShSetChess *nc = (ShSetChess *)realloc(cat->chess, ncap * sizeof(ShSetChess));
                if (!nc) break;
                cat->chess = nc;
                cat->chess_cap = ncap;
            }
            ShSetChess *c = &cat->chess[cat->chess_cnt++];
            memset(c, 0, sizeof(*c));
            snprintf(c->chess_id, sizeof(c->chess_id), "%s", cid);
            c->visible = true;
            c->default_skill = 0;

            const uint8_t *v = NULL; size_t vl = 0;
            if (sjs_find_key(obj, olen, "baseId", &v, &vl)) sjs_read_str(v, vl, 0, c->base_id, sizeof(c->base_id), NULL);
            if (sjs_find_key(obj, olen, "goldenId", &v, &vl)) sjs_read_str(v, vl, 0, c->golden_id, sizeof(c->golden_id), NULL);
            if (sjs_find_key(obj, olen, "charId", &v, &vl)) sjs_read_str(v, vl, 0, c->char_id, sizeof(c->char_id), NULL);
            if (sjs_find_key(obj, olen, "chessType", &v, &vl)) {
                char ct[24] = "";
                if (sjs_read_str(v, vl, 0, ct, sizeof(ct), NULL) && strcmp(ct, "NORMAL") == 0) {
                    c->is_normal_type = true;
                }
            }
            if (sjs_find_key(obj, olen, "isGolden", &v, &vl) && vl >= 4u && memcmp(v, "true", 4u) == 0) c->is_golden = true;
            if (sjs_find_key(obj, olen, "visible", &v, &vl) && vl >= 5u && memcmp(v, "false", 5u) == 0) c->visible = false;
            if (sjs_find_key(obj, olen, "isHidden", &v, &vl) && vl >= 4u && memcmp(v, "true", 4u) == 0) c->is_hidden = true;
            if (sjs_find_key(obj, olen, "isDiy", &v, &vl) && vl >= 4u && memcmp(v, "true", 4u) == 0) c->is_diy = true;

            if (sjs_find_key(obj, olen, "skill", &v, &vl) && vl >= 2u && v[0] == '{') {
                const uint8_t *iv = NULL; size_t ivl = 0;
                int64_t idx = 0;
                if (sjs_find_key(v, vl, "index", &iv, &ivl) && sjs_parse_int(iv, ivl, &idx)) {
                    c->default_skill = (int8_t)idx;
                }
            }
            if (sjs_find_key(obj, olen, "skills", &v, &vl) && vl >= 2u && v[0] == '[') {
                size_t ap = sjs_skip_ws(v, vl, 1u);
                while (ap < vl && v[ap] != ']' && c->skill_count < SH_SET_MAX_SKILLS) {
                    size_t ae = sjs_skip_val(v, vl, ap);
                    if (ae == SIZE_MAX) break;
                    int64_t sk = -1;
                    if (v[ap] == '{') {
                        const uint8_t *iv = NULL; size_t ivl = 0;
                        if (sjs_find_key(v + ap, ae - ap, "index", &iv, &ivl)) (void)sjs_parse_int(iv, ivl, &sk);
                    } else {
                        (void)sjs_parse_int(v + ap, ae - ap, &sk);
                    }
                    if (sk >= 0 && sk <= 9) c->skills[c->skill_count++] = (int8_t)sk;
                    ap = sjs_skip_ws(v, vl, ae);
                    if (ap < vl && v[ap] == ',') ap = sjs_skip_ws(v, vl, ap + 1u);
                }
            }
            if (sjs_find_key(obj, olen, "modules", &v, &vl) && vl >= 2u && v[0] == '[') {
                size_t ap = sjs_skip_ws(v, vl, 1u);
                while (ap < vl && v[ap] != ']' && c->module_count < SH_SET_MAX_MODULES) {
                    size_t ae = sjs_skip_val(v, vl, ap);
                    if (ae == SIZE_MAX) break;
                    if (v[ap] == '{') {
                        const uint8_t *mv = NULL; size_t mvl = 0;
                        char mid[48] = "";
                        if (sjs_find_key(v + ap, ae - ap, "uniEquipId", &mv, &mvl) &&
                            sjs_read_str(mv, mvl, 0, mid, sizeof(mid), NULL) && mid[0]) {
                            snprintf(c->modules[c->module_count], sizeof(c->modules[0]), "%s", mid);
                            const uint8_t *dv = NULL; size_t dvl = 0;
                            if (sjs_find_key(v + ap, ae - ap, "isDefault", &dv, &dvl) &&
                                dvl >= 4u && memcmp(dv, "true", 4u) == 0) {
                                snprintf(c->default_module, sizeof(c->default_module), "%s", mid);
                            }
                            c->module_count++;
                        }
                    }
                    ap = sjs_skip_ws(v, vl, ae);
                    if (ap < vl && v[ap] == ',') ap = sjs_skip_ws(v, vl, ap + 1u);
                }
                if (!c->default_module[0] && c->module_count > 0u) {
                    snprintf(c->default_module, sizeof(c->default_module), "%s", c->modules[0]);
                }
            }

            /* Register visible normal non-diy chess charIds into cultivation & card sets */
            if (!c->is_golden && !c->is_diy && c->visible && !c->is_hidden &&
                (!c->base_id[0] || strcmp(c->base_id, c->chess_id) == 0) && c->char_id[0]) {
                strset_add(&cat->cultivation_chars, c->char_id);
                strset_add(&cat->card_chars, c->char_id);
            }

            p = sjs_skip_ws(raw, len, ve);
            if (p < len && raw[p] == ',') p = sjs_skip_ws(raw, len, p + 1u);
        }
    }
    free(raw);
}

static void parse_str_array(const uint8_t *arr, size_t len, ShStrSet *dst) {
    if (!arr || len < 2u || arr[0] != '[') return;
    size_t p = sjs_skip_ws(arr, len, 1u);
    while (p < len && arr[p] != ']') {
        char buf[64] = "";
        size_t end = 0;
        if (!sjs_read_str(arr, len, p, buf, sizeof(buf), &end)) break;
        if (buf[0]) strset_add(dst, buf);
        p = sjs_skip_ws(arr, len, end);
        if (p < len && arr[p] == ',') p = sjs_skip_ws(arr, len, p + 1u);
    }
}

static void parse_backups_json(ShSettingsCatalog *cat, const char *path) {
    size_t len = 0;
    uint8_t *raw = s_read_file(path, &len);
    if (!raw) return;
    const uint8_t *diy = NULL; size_t diyl = 0;
    if (sjs_find_key(raw, len, "diy", &diy, &diyl) && diyl >= 2u && diy[0] == '{') {
        const uint8_t *v = NULL; size_t vl = 0;
        if (sjs_find_key(diy, diyl, "ownedPool", &v, &vl)) {
            parse_str_array(v, vl, &cat->owned_pool);
            for (size_t i = 0; i < cat->owned_pool.count; i++) {
                strset_add(&cat->cultivation_chars, cat->owned_pool.items[i]);
                strset_add(&cat->card_chars, cat->owned_pool.items[i]);
            }
        }
        if (sjs_find_key(diy, diyl, "excluded", &v, &vl)) {
            parse_str_array(v, vl, &cat->excluded_pool);
        }
        if (sjs_find_key(diy, diyl, "operators", &v, &vl) && vl >= 2u && v[0] == '{') {
            size_t p = sjs_skip_ws(v, vl, 1u);
            while (p < vl && v[p] != '}') {
                char cid[48] = "";
                size_t ke = 0;
                if (!sjs_read_str(v, vl, p, cid, sizeof(cid), &ke)) break;
                p = sjs_skip_ws(v, vl, ke);
                if (p >= vl || v[p] != ':') break;
                p = sjs_skip_ws(v, vl, p + 1u);
                size_t ve = sjs_skip_val(v, vl, p);
                if (ve == SIZE_MAX) break;
                if (cid[0]) {
                    strset_add(&cat->diy_operators, cid);
                    strset_add(&cat->card_chars, cid);
                }
                p = sjs_skip_ws(v, vl, ve);
                if (p < vl && v[p] == ',') p = sjs_skip_ws(v, vl, p + 1u);
            }
        }
        if (sjs_find_key(diy, diyl, "slots", &v, &vl) && vl >= 2u && v[0] == '{') {
            size_t p = sjs_skip_ws(v, vl, 1u);
            while (p < vl && v[p] != '}' && cat->diy_slot_cnt < SH_SET_MAX_DIY_SLOTS) {
                char sid[48] = "";
                size_t ke = 0;
                if (!sjs_read_str(v, vl, p, sid, sizeof(sid), &ke)) break;
                p = sjs_skip_ws(v, vl, ke);
                if (p >= vl || v[p] != ':') break;
                p = sjs_skip_ws(v, vl, p + 1u);
                size_t ve = sjs_skip_val(v, vl, p);
                if (ve == SIZE_MAX) break;
                const uint8_t *tv = NULL; size_t tvl = 0;
                int64_t tier = 5;
                if (sjs_find_key(v + p, ve - p, "tier", &tv, &tvl)) (void)sjs_parse_int(tv, tvl, &tier);
                ShSetDiySlot *sl = &cat->diy_slots[cat->diy_slot_cnt++];
                snprintf(sl->slot_id, sizeof(sl->slot_id), "%s", sid);
                sl->tier = (uint8_t)tier;
                p = sjs_skip_ws(v, vl, ve);
                if (p < vl && v[p] == ',') p = sjs_skip_ws(v, vl, p + 1u);
            }
        }
        if (sjs_find_key(diy, diyl, "locked", &v, &vl) && vl >= 2u && v[0] == '{') {
            static const char *const tiers[2] = { "5", "6" };
            for (int ti = 0; ti < 2; ti++) {
                const uint8_t *tobj = NULL; size_t tlen = 0;
                if (!sjs_find_key(v, vl, tiers[ti], &tobj, &tlen) || tlen < 2u || tobj[0] != '{') continue;
                size_t p = sjs_skip_ws(tobj, tlen, 1u);
                while (p < tlen && tobj[p] != '}') {
                    char cid[48] = "";
                    size_t ke = 0;
                    if (!sjs_read_str(tobj, tlen, p, cid, sizeof(cid), &ke)) break;
                    p = sjs_skip_ws(tobj, tlen, ke);
                    if (p >= tlen || tobj[p] != ':') break;
                    p = sjs_skip_ws(tobj, tlen, p + 1u);
                    size_t ve = sjs_skip_val(tobj, tlen, p);
                    if (ve == SIZE_MAX) break;
                    if (cat->diy_proto_cnt == cat->diy_proto_cap) {
                        size_t ncap = cat->diy_proto_cap ? cat->diy_proto_cap * 2u : 32u;
                        ShSetDiyProto *np = (ShSetDiyProto *)realloc(cat->diy_protos, ncap * sizeof(ShSetDiyProto));
                        if (!np) break;
                        cat->diy_protos = np;
                        cat->diy_proto_cap = ncap;
                    }
                    ShSetDiyProto *pr = &cat->diy_protos[cat->diy_proto_cnt++];
                    memset(pr, 0, sizeof(*pr));
                    snprintf(pr->char_id, sizeof(pr->char_id), "%s", cid);
                    pr->tier = (uint8_t)(ti == 0 ? 5 : 6);
                    const uint8_t *sv = NULL; size_t svl = 0;
                    int64_t ski = 0;
                    if (sjs_find_key(tobj + p, ve - p, "skillIndex", &sv, &svl) && sjs_parse_int(sv, svl, &ski)) {
                        pr->locked_skill = (int8_t)ski;
                    }
                    const uint8_t *ev = NULL; size_t evl = 0;
                    if (sjs_find_key(tobj + p, ve - p, "uniEquipId", &ev, &evl) && evl >= 2u && ev[0] == '"') {
                        sjs_read_str(ev, evl, 0, pr->locked_equip, sizeof(pr->locked_equip), NULL);
                    }
                    p = sjs_skip_ws(tobj, tlen, ve);
                    if (p < tlen && tobj[p] == ',') p = sjs_skip_ws(tobj, tlen, p + 1u);
                }
            }
        }
    }
    free(raw);
}

static void parse_card_roster_json(ShSettingsCatalog *cat, const char *path) {
    size_t len = 0;
    uint8_t *raw = s_read_file(path, &len);
    if (!raw) return;
    const uint8_t *ops = NULL; size_t opsl = 0;
    if (sjs_find_key(raw, len, "operators", &ops, &opsl) && opsl >= 2u && ops[0] == '[') {
        size_t p = sjs_skip_ws(ops, opsl, 1u);
        while (p < opsl && ops[p] != ']') {
            size_t ve = sjs_skip_val(ops, opsl, p);
            if (ve == SIZE_MAX) break;
            if (ops[p] == '{') {
                const uint8_t *cv = NULL; size_t cvl = 0;
                char cid[48] = "";
                if (sjs_find_key(ops + p, ve - p, "charId", &cv, &cvl) &&
                    sjs_read_str(cv, cvl, 0, cid, sizeof(cid), NULL) && cid[0]) {
                    strset_add(&cat->card_chars, cid);
                }
            }
            p = sjs_skip_ws(ops, opsl, ve);
            if (p < opsl && ops[p] == ',') p = sjs_skip_ws(ops, opsl, p + 1u);
        }
    }
    free(raw);
}

SH_API ShSettingsCatalog *sh_settings_catalog_load(const char *version_data_dir,
                                                   const char *root_data_dir) {
    ShSettingsCatalog *cat = (ShSettingsCatalog *)calloc(1u, sizeof(ShSettingsCatalog));
    if (!cat) return NULL;
    char pbuf[PATH_MAX + 64];
    if (version_data_dir && version_data_dir[0]) {
        snprintf(pbuf, sizeof(pbuf), "%s/chess.json", version_data_dir);
        parse_chess_json(cat, pbuf);
        snprintf(pbuf, sizeof(pbuf), "%s/backups.json", version_data_dir);
        parse_backups_json(cat, pbuf);
    }
    const char *cr_root = (root_data_dir && root_data_dir[0]) ? root_data_dir : version_data_dir;
    if (cr_root && cr_root[0]) {
        snprintf(pbuf, sizeof(pbuf), "%s/card-roster.json", cr_root);
        parse_card_roster_json(cat, pbuf);
    }
    return cat;
}

SH_API void sh_settings_catalog_destroy(ShSettingsCatalog *cat) {
    if (!cat) return;
    free(cat->chess);
    free(cat->diy_protos);
    strset_free(&cat->owned_pool);
    strset_free(&cat->excluded_pool);
    strset_free(&cat->diy_operators);
    strset_free(&cat->cultivation_chars);
    strset_free(&cat->card_chars);
    free(cat);
}

/* =========================================================================
 * 1. room.loadout { entries, ops? } — Strict Validation & Normalization
 * ========================================================================= */

static void set_err(char *code, size_t ccap, char *det, size_t dcap, const char *c, const char *d) {
    if (code && ccap > 0) snprintf(code, ccap, "%s", c);
    if (det && dcap > 0) snprintf(det, dcap, "%s", d ? d : "");
}

SH_API bool sh_settings_check_loadout(
    const ShSettingsCatalog *cat,
    const uint8_t *entries_json, size_t entries_len,
    const uint8_t *ops_json, size_t ops_len,
    char **out_loadout_json,
    char **out_ops_json,
    char *err_code, size_t err_code_cap,
    char *err_detail, size_t err_detail_cap) {
    if (out_loadout_json) *out_loadout_json = NULL;
    if (out_ops_json) *out_ops_json = NULL;

    if (!entries_json || entries_len < 2u || entries_json[0] != '{') {
        set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "entries must be an object");
        return false;
    }

    SStrBuf lo_sb = {0};
    ssb_char(&lo_sb, '{');
    bool first_lo = true;

    size_t pos = sjs_skip_ws(entries_json, entries_len, 1u);
    uint32_t entry_cnt = 0u;
    while (pos < entries_len && entries_json[pos] != '}') {
        char cid[64] = "";
        size_t ke = 0;
        if (entries_json[pos] != '"' || ++entry_cnt > 256u ||
            !sjs_read_str(entries_json, entries_len, pos, cid, sizeof(cid), &ke) || !is_valid_id(cid)) {
            ssb_free(&lo_sb);
            set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "bad loadout key");
            return false;
        }
        pos = sjs_skip_ws(entries_json, entries_len, ke);
        if (pos >= entries_len || entries_json[pos] != ':') {
            ssb_free(&lo_sb);
            set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "malformed loadout");
            return false;
        }
        pos = sjs_skip_ws(entries_json, entries_len, pos + 1u);
        size_t ve = sjs_skip_val(entries_json, entries_len, pos);
        if (ve == SIZE_MAX || entries_json[pos] != '{') {
            ssb_free(&lo_sb);
            set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "loadout entry must be object");
            return false;
        }
        /* Strictly inspect entry keys: ONLY "skill" and "module" allowed */
        const uint8_t *eo = entries_json + pos;
        size_t eol = ve - pos;
        bool has_skill = false, has_mod = false, mod_is_null = false;
        int64_t skill_v = 0;
        char mod_v[64] = "";
        size_t ep = sjs_skip_ws(eo, eol, 1u);
        while (ep < eol && eo[ep] != '}') {
            char ek[32] = "";
            size_t eke = 0;
            if (!sjs_read_str(eo, eol, ep, ek, sizeof(ek), &eke)) {
                ssb_free(&lo_sb);
                set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "bad entry key");
                return false;
            }
            ep = sjs_skip_ws(eo, eol, eke);
            if (ep >= eol || eo[ep] != ':') {
                ssb_free(&lo_sb);
                set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "malformed entry");
                return false;
            }
            ep = sjs_skip_ws(eo, eol, ep + 1u);
            size_t eve = sjs_skip_val(eo, eol, ep);
            if (eve == SIZE_MAX) {
                ssb_free(&lo_sb);
                set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "malformed entry val");
                return false;
            }
            if (strcmp(ek, "skill") == 0) {
                if (!sjs_parse_int(eo + ep, eve - ep, &skill_v) || skill_v < 0 || skill_v > 9) {
                    ssb_free(&lo_sb);
                    set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "bad skill");
                    return false;
                }
                has_skill = true;
            } else if (strcmp(ek, "module") == 0) {
                if (eve - ep == 4u && memcmp(eo + ep, "null", 4u) == 0) {
                    mod_is_null = true;
                    has_mod = true;
                } else if (eo[ep] == '"' && sjs_read_str(eo, eol, ep, mod_v, sizeof(mod_v), NULL) && is_valid_id(mod_v)) {
                    mod_is_null = false;
                    has_mod = true;
                } else {
                    ssb_free(&lo_sb);
                    set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "bad module");
                    return false;
                }
            } else {
                ssb_free(&lo_sb);
                set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "unknown loadout entry key");
                return false;
            }
            ep = sjs_skip_ws(eo, eol, eve);
            if (ep < eol && eo[ep] == ',') ep = sjs_skip_ws(eo, eol, ep + 1u);
        }

        /* Semantic validation against chess catalog */
        if (cat && cat->chess_cnt > 0u) {
            const ShSetChess *base = find_chess(cat, cid);
            if (!base || base->is_golden || !base->visible || base->is_hidden || base->is_diy ||
                (base->base_id[0] && strcmp(base->base_id, cid) != 0)) {
                ssb_free(&lo_sb);
                set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_TARGET", "unknown chess");
                return false;
            }
            const ShSetChess *golden = base->golden_id[0] ? find_chess(cat, base->golden_id) : NULL;
            int8_t eff_skill = has_skill ? (int8_t)skill_v : base->default_skill;
            bool sk_ok = false;
            if (base->skill_count > 0u) {
                for (uint8_t si = 0; si < base->skill_count; si++) {
                    if (base->skills[si] == eff_skill) { sk_ok = true; break; }
                }
            } else {
                sk_ok = (eff_skill == base->default_skill);
            }
            if (!sk_ok) {
                ssb_free(&lo_sb);
                set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_TARGET", "skill not available");
                return false;
            }
            if (has_mod && !golden) {
                ssb_free(&lo_sb);
                set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_TARGET", "no elite module");
                return false;
            }
            const char *def_mod = (golden && golden->default_module[0]) ? golden->default_module : NULL;
            const char *eff_mod = NULL;
            if (golden) {
                eff_mod = has_mod ? (mod_is_null ? NULL : mod_v) : def_mod;
                bool mod_ok = false;
                if (eff_mod == NULL) {
                    mod_ok = (golden->module_count == 0u);
                } else if (strcmp(eff_mod, "none") == 0) {
                    mod_ok = (golden->module_count > 0u);
                } else {
                    for (uint8_t mi = 0; mi < golden->module_count; mi++) {
                        if (strcmp(golden->modules[mi], eff_mod) == 0) { mod_ok = true; break; }
                    }
                }
                if (!mod_ok) {
                    ssb_free(&lo_sb);
                    set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_TARGET", "module not available");
                    return false;
                }
            }
            bool same_mod = (eff_mod == NULL && def_mod == NULL) ||
                            (eff_mod != NULL && def_mod != NULL && strcmp(eff_mod, def_mod) == 0);
            if (!(eff_skill == base->default_skill && same_mod)) {
                if (!first_lo) ssb_char(&lo_sb, ',');
                first_lo = false;
                ssb_json_str(&lo_sb, cid);
                ssb_lit(&lo_sb, ":{\"skill\":");
                ssb_i64(&lo_sb, eff_skill);
                ssb_lit(&lo_sb, ",\"module\":");
                if (eff_mod) ssb_json_str(&lo_sb, eff_mod);
                else ssb_lit(&lo_sb, "null");
                ssb_char(&lo_sb, '}');
            }
        } else {
            if (!first_lo) ssb_char(&lo_sb, ',');
            first_lo = false;
            ssb_json_str(&lo_sb, cid);
            ssb_lit(&lo_sb, ":{\"skill\":");
            ssb_i64(&lo_sb, has_skill ? skill_v : 0);
            ssb_lit(&lo_sb, ",\"module\":");
            if (has_mod && !mod_is_null) ssb_json_str(&lo_sb, mod_v);
            else ssb_lit(&lo_sb, "null");
            ssb_char(&lo_sb, '}');
        }

        pos = sjs_skip_ws(entries_json, entries_len, ve);
        if (pos < entries_len && entries_json[pos] == ',') pos = sjs_skip_ws(entries_json, entries_len, pos + 1u);
    }
    ssb_char(&lo_sb, '}');

    /* Validate optional ops */
    SStrBuf ops_sb = {0};
    ssb_char(&ops_sb, '{');
    bool first_op = true;
    if (ops_json && ops_len > 0u && !(ops_len == 4u && memcmp(ops_json, "null", 4u) == 0)) {
        if (ops_len < 2u || ops_json[0] != '{') {
            ssb_free(&lo_sb);
            ssb_free(&ops_sb);
            set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "ops must be object");
            return false;
        }
        size_t opos = sjs_skip_ws(ops_json, ops_len, 1u);
        uint32_t ocnt = 0u;
        while (opos < ops_len && ops_json[opos] != '}') {
            char chid[64] = "";
            size_t ke = 0;
            if (ops_json[opos] != '"' || ++ocnt > 256u ||
                !sjs_read_str(ops_json, ops_len, opos, chid, sizeof(chid), &ke) || !is_valid_id(chid)) {
                ssb_free(&lo_sb); ssb_free(&ops_sb);
                set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "bad ops key");
                return false;
            }
            opos = sjs_skip_ws(ops_json, ops_len, ke);
            if (opos >= ops_len || ops_json[opos] != ':') {
                ssb_free(&lo_sb); ssb_free(&ops_sb);
                set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "malformed ops");
                return false;
            }
            opos = sjs_skip_ws(ops_json, ops_len, opos + 1u);
            size_t ve = sjs_skip_val(ops_json, ops_len, opos);
            if (ve == SIZE_MAX || ops_json[opos] != '{') {
                ssb_free(&lo_sb); ssb_free(&ops_sb);
                set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "ops entry must be object");
                return false;
            }
            const uint8_t *eo = ops_json + opos;
            size_t eol = ve - opos;
            bool has_pot = false, has_cult = false;
            int64_t pot = 6, cult = 3;
            size_t ep = sjs_skip_ws(eo, eol, 1u);
            uint32_t kcnt = 0u;
            while (ep < eol && eo[ep] != '}') {
                char ek[32] = "";
                size_t eke = 0;
                if (!sjs_read_str(eo, eol, ep, ek, sizeof(ek), &eke)) {
                    ssb_free(&lo_sb); ssb_free(&ops_sb);
                    set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "bad ops field");
                    return false;
                }
                ep = sjs_skip_ws(eo, eol, eke);
                if (ep >= eol || eo[ep] != ':') {
                    ssb_free(&lo_sb); ssb_free(&ops_sb);
                    set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "malformed ops entry");
                    return false;
                }
                ep = sjs_skip_ws(eo, eol, ep + 1u);
                size_t eve = sjs_skip_val(eo, eol, ep);
                if (eve == SIZE_MAX) {
                    ssb_free(&lo_sb); ssb_free(&ops_sb);
                    set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "malformed ops val");
                    return false;
                }
                kcnt++;
                if (strcmp(ek, "potential") == 0) {
                    if (!sjs_parse_int(eo + ep, eve - ep, &pot) || pot < 1 || pot > 6) {
                        ssb_free(&lo_sb); ssb_free(&ops_sb);
                        set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "bad potential");
                        return false;
                    }
                    has_pot = true;
                } else if (strcmp(ek, "cultivate") == 0) {
                    if (!sjs_parse_int(eo + ep, eve - ep, &cult) || cult < 0 || cult > 3) {
                        ssb_free(&lo_sb); ssb_free(&ops_sb);
                        set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "bad cultivate");
                        return false;
                    }
                    has_cult = true;
                } else {
                    ssb_free(&lo_sb); ssb_free(&ops_sb);
                    set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "unknown ops field");
                    return false;
                }
                ep = sjs_skip_ws(eo, eol, eve);
                if (ep < eol && eo[ep] == ',') ep = sjs_skip_ws(eo, eol, ep + 1u);
            }
            if (kcnt == 0u || (!has_pot && !has_cult)) {
                ssb_free(&lo_sb); ssb_free(&ops_sb);
                set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_MSG", "empty ops entry");
                return false;
            }
            if (cat && cat->cultivation_chars.count > 0u && !strset_has(&cat->cultivation_chars, chid)) {
                ssb_free(&lo_sb); ssb_free(&ops_sb);
                set_err(err_code, err_code_cap, err_detail, err_detail_cap, "BAD_TARGET", "unknown operator");
                return false;
            }
            if (!(pot == 6 && cult == 3)) {
                if (!first_op) ssb_char(&ops_sb, ',');
                first_op = false;
                ssb_json_str(&ops_sb, chid);
                ssb_lit(&ops_sb, ":{\"potential\":");
                ssb_i64(&ops_sb, pot);
                ssb_lit(&ops_sb, ",\"cultivate\":");
                ssb_i64(&ops_sb, cult);
                ssb_char(&ops_sb, '}');
            }
            opos = sjs_skip_ws(ops_json, ops_len, ve);
            if (opos < ops_len && ops_json[opos] == ',') opos = sjs_skip_ws(ops_json, ops_len, opos + 1u);
        }
    }
    ssb_char(&ops_sb, '}');

    if (out_loadout_json) *out_loadout_json = lo_sb.data;
    else ssb_free(&lo_sb);
    if (out_ops_json) *out_ops_json = ops_sb.data;
    else ssb_free(&ops_sb);
    return true;
}

/* =========================================================================
 * 2. room.ownership { notOwned } — Lenient Filter (Sorted Dedup Array)
 * ========================================================================= */

SH_API bool sh_settings_check_ownership(
    const ShSettingsCatalog *cat,
    const uint8_t *list_json, size_t list_len,
    char **out_json,
    char *err_code, size_t err_code_cap) {
    if (out_json) *out_json = NULL;
    if (!list_json || list_len < 2u || list_json[0] != '[') {
        set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
        return false;
    }
    ShStrSet kept = {0};
    size_t pos = sjs_skip_ws(list_json, list_len, 1u);
    uint32_t cnt = 0u;
    while (pos < list_len && list_json[pos] != ']') {
        char id[64] = "";
        size_t end = 0;
        if (list_json[pos] != '"' || ++cnt > 160u ||
            !sjs_read_str(list_json, list_len, pos, id, sizeof(id), &end) || !is_valid_id(id)) {
            strset_free(&kept);
            set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
            return false;
        }
        if (!cat || cat->chess_cnt == 0u) {
            strset_add(&kept, id);
        } else {
            const ShSetChess *c = find_chess(cat, id);
            if (c && c->is_normal_type && !c->is_golden && c->visible && !c->is_hidden && !c->is_diy) {
                strset_add(&kept, id);
            }
        }
        pos = sjs_skip_ws(list_json, list_len, end);
        if (pos < list_len && list_json[pos] == ',') pos = sjs_skip_ws(list_json, list_len, pos + 1u);
    }
    if (kept.count > 1u) qsort(kept.items, kept.count, sizeof(char *), cmp_str_ptr);
    SStrBuf sb = {0};
    ssb_char(&sb, '[');
    for (size_t i = 0; i < kept.count; i++) {
        if (i > 0u) ssb_char(&sb, ',');
        ssb_json_str(&sb, kept.items[i]);
    }
    ssb_char(&sb, ']');
    strset_free(&kept);
    if (out_json) *out_json = sb.data;
    else ssb_free(&sb);
    return true;
}

/* =========================================================================
 * 3. room.diy { picks } — Lenient Filter Against Slots, Prototypes & Kits
 * ========================================================================= */

typedef struct ParsedDiyPick {
    char   slot_id[48];
    char   char_id[48];
    bool   has_skill;
    int8_t skill_idx;
    bool   has_equip;
    char   equip_id[48];
} ParsedDiyPick;

static const ShSetDiyProto *find_diy_proto(const ShSettingsCatalog *cat, uint8_t tier, const char *char_id) {
    if (!cat || !char_id) return NULL;
    for (size_t i = 0; i < cat->diy_proto_cnt; i++) {
        if (cat->diy_protos[i].tier == tier && strcmp(cat->diy_protos[i].char_id, char_id) == 0) {
            return &cat->diy_protos[i];
        }
    }
    return NULL;
}

SH_API bool sh_settings_check_diy(
    const ShSettingsCatalog *cat,
    const uint8_t *picks_json, size_t picks_len,
    ShIsKittedFn is_kitted, const void *kitted_ctx,
    bool collab_on,
    char **out_json,
    char *err_code, size_t err_code_cap) {
    if (out_json) *out_json = NULL;
    if (!picks_json || picks_len < 2u || picks_json[0] != '{') {
        set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
        return false;
    }

    ParsedDiyPick raw_picks[16];
    size_t raw_cnt = 0u;
    size_t pos = sjs_skip_ws(picks_json, picks_len, 1u);
    uint32_t kcnt = 0u;
    while (pos < picks_len && picks_json[pos] != '}') {
        char sid[48] = "";
        size_t ke = 0;
        if (picks_json[pos] != '"' || ++kcnt > 12u ||
            !sjs_read_str(picks_json, picks_len, pos, sid, sizeof(sid), &ke) || !is_valid_id(sid)) {
            set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
            return false;
        }
        pos = sjs_skip_ws(picks_json, picks_len, ke);
        if (pos >= picks_len || picks_json[pos] != ':') {
            set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
            return false;
        }
        pos = sjs_skip_ws(picks_json, picks_len, pos + 1u);
        size_t ve = sjs_skip_val(picks_json, picks_len, pos);
        if (ve == SIZE_MAX) {
            set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
            return false;
        }
        size_t vlen = ve - pos;
        if (!(vlen == 4u && memcmp(picks_json + pos, "null", 4u) == 0)) {
            if (picks_json[pos] != '{') {
                set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
                return false;
            }
            const uint8_t *po = picks_json + pos;
            ParsedDiyPick pk;
            memset(&pk, 0, sizeof(pk));
            snprintf(pk.slot_id, sizeof(pk.slot_id), "%s", sid);
            const uint8_t *fv = NULL; size_t fl = 0;
            if (!sjs_find_key(po, vlen, "charId", &fv, &fl) || fl < 2u || fv[0] != '"' ||
                !sjs_read_str(fv, fl, 0, pk.char_id, sizeof(pk.char_id), NULL) || !is_valid_id(pk.char_id)) {
                set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
                return false;
            }
            if (sjs_find_key(po, vlen, "skillIndex", &fv, &fl) && !(fl == 4u && memcmp(fv, "null", 4u) == 0)) {
                int64_t si = -1;
                if (!sjs_parse_int(fv, fl, &si) || si < 0 || si > 9) {
                    set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
                    return false;
                }
                pk.has_skill = true;
                pk.skill_idx = (int8_t)si;
            }
            if (sjs_find_key(po, vlen, "uniEquipId", &fv, &fl) && !(fl == 4u && memcmp(fv, "null", 4u) == 0)) {
                if (fl < 2u || fv[0] != '"' ||
                    !sjs_read_str(fv, fl, 0, pk.equip_id, sizeof(pk.equip_id), NULL) || !is_valid_id(pk.equip_id)) {
                    set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
                    return false;
                }
                pk.has_equip = true;
            }
            if (raw_cnt < 16u) raw_picks[raw_cnt++] = pk;
        }
        pos = sjs_skip_ws(picks_json, picks_len, ve);
        if (pos < picks_len && picks_json[pos] == ',') pos = sjs_skip_ws(picks_json, picks_len, pos + 1u);
    }

    SStrBuf sb = {0};
    ssb_char(&sb, '{');
    bool first = true;
    ShStrSet used_owned = {0};
    ShStrSet used_t5 = {0};
    ShStrSet used_t6 = {0};

    if (cat && cat->diy_slot_cnt > 0u) {
        for (size_t si = 0; si < cat->diy_slot_cnt; si++) {
            const ShSetDiySlot *sl = &cat->diy_slots[si];
            const ParsedDiyPick *pk = NULL;
            for (size_t ri = 0; ri < raw_cnt; ri++) {
                if (strcmp(raw_picks[ri].slot_id, sl->slot_id) == 0) { pk = &raw_picks[ri]; break; }
            }
            if (!pk) continue;
            if (is_kitted && !is_kitted(kitted_ctx, pk->char_id)) continue;
            ShStrSet *tier_used = (sl->tier == 5u) ? &used_t5 : &used_t6;
            if (strset_has(tier_used, pk->char_id)) continue;

            const ShSetDiyProto *pr = find_diy_proto(cat, sl->tier, pk->char_id);
            int8_t out_sk = 0;
            const char *out_eq = NULL;
            if (pr) {
                if (pk->has_skill && pk->skill_idx != pr->locked_skill) continue;
                if (pk->has_equip && strcmp(pk->equip_id, pr->locked_equip) != 0) continue;
                out_sk = pr->locked_skill;
                out_eq = pr->locked_equip[0] ? pr->locked_equip : NULL;
            } else {
                bool is_owned = strset_has(&cat->owned_pool, pk->char_id);
                bool is_collab = collab_on && strset_has(&cat->excluded_pool, pk->char_id);
                if (!is_owned && !is_collab) continue;
                if (strset_has(&used_owned, pk->char_id)) continue;
                out_sk = pk->has_skill ? pk->skill_idx : 2;
                if (out_sk < 0 || out_sk > 2) continue;
                out_eq = pk->has_equip ? pk->equip_id : NULL;
                strset_add(&used_owned, pk->char_id);
            }
            strset_add(tier_used, pk->char_id);

            if (!first) ssb_char(&sb, ',');
            first = false;
            ssb_json_str(&sb, sl->slot_id);
            ssb_lit(&sb, ":{\"charId\":");
            ssb_json_str(&sb, pk->char_id);
            ssb_lit(&sb, ",\"skillIndex\":");
            ssb_i64(&sb, out_sk);
            ssb_lit(&sb, ",\"uniEquipId\":");
            if (out_eq) ssb_json_str(&sb, out_eq);
            else ssb_lit(&sb, "null");
            ssb_char(&sb, '}');
        }
        /* Also validate & preserve bench slots (diyBench_5_1, diyBench_5_2, diyBench_6_1, diyBench_6_2) */
        static const char *const kBenchKeys[4] = {
            "diyBench_5_1", "diyBench_5_2", "diyBench_6_1", "diyBench_6_2"
        };
        static const uint8_t kBenchTiers[4] = { 5u, 5u, 6u, 6u };
        for (size_t bi = 0; bi < 4u; bi++) {
            const ParsedDiyPick *pk = NULL;
            for (size_t ri = 0; ri < raw_cnt; ri++) {
                if (strcmp(raw_picks[ri].slot_id, kBenchKeys[bi]) == 0) { pk = &raw_picks[ri]; break; }
            }
            if (!pk) continue;
            if (is_kitted && !is_kitted(kitted_ctx, pk->char_id)) continue;
            uint8_t btier = kBenchTiers[bi];
            ShStrSet *tier_used = (btier == 5u) ? &used_t5 : &used_t6;
            if (strset_has(tier_used, pk->char_id)) continue;

            const ShSetDiyProto *pr = find_diy_proto(cat, btier, pk->char_id);
            int8_t out_sk = 0;
            const char *out_eq = NULL;
            if (pr) {
                if (pk->has_skill && pk->skill_idx != pr->locked_skill) continue;
                if (pk->has_equip && strcmp(pk->equip_id, pr->locked_equip) != 0) continue;
                out_sk = pr->locked_skill;
                out_eq = pr->locked_equip[0] ? pr->locked_equip : NULL;
            } else {
                bool is_owned = strset_has(&cat->owned_pool, pk->char_id);
                bool is_collab = collab_on && strset_has(&cat->excluded_pool, pk->char_id);
                if (!is_owned && !is_collab) continue;
                if (strset_has(&used_owned, pk->char_id)) continue;
                out_sk = pk->has_skill ? pk->skill_idx : 2;
                if (out_sk < 0 || out_sk > 2) continue;
                out_eq = pk->has_equip ? pk->equip_id : NULL;
                strset_add(&used_owned, pk->char_id);
            }
            strset_add(tier_used, pk->char_id);

            if (!first) ssb_char(&sb, ',');
            first = false;
            ssb_json_str(&sb, kBenchKeys[bi]);
            ssb_lit(&sb, ":{\"charId\":");
            ssb_json_str(&sb, pk->char_id);
            ssb_lit(&sb, ",\"skillIndex\":");
            ssb_i64(&sb, out_sk);
            ssb_lit(&sb, ",\"uniEquipId\":");
            if (out_eq) ssb_json_str(&sb, out_eq);
            else ssb_lit(&sb, "null");
            ssb_char(&sb, '}');
        }
    }
    ssb_char(&sb, '}');
    strset_free(&used_owned);
    strset_free(&used_t5);
    strset_free(&used_t6);
    if (out_json) *out_json = sb.data;
    else ssb_free(&sb);
    return true;
}

/* =========================================================================
 * 4. room.skins { choices }
 * ========================================================================= */

SH_API bool sh_settings_check_skins(
    const uint8_t *choices_json, size_t choices_len,
    char **out_json,
    char *err_code, size_t err_code_cap) {
    if (out_json) *out_json = NULL;
    if (!choices_json || choices_len < 2u || choices_json[0] != '{') {
        set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
        return false;
    }
    SStrBuf sb = {0};
    ssb_char(&sb, '{');
    bool first = true;
    size_t pos = sjs_skip_ws(choices_json, choices_len, 1u);
    uint32_t cnt = 0u;
    while (pos < choices_len && choices_json[pos] != '}') {
        char k[64] = "", v[64] = "";
        size_t ke = 0, ve = 0;
        if (choices_json[pos] != '"' || ++cnt > 256u ||
            !sjs_read_str(choices_json, choices_len, pos, k, sizeof(k), &ke) || !is_valid_id(k)) {
            ssb_free(&sb);
            set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
            return false;
        }
        pos = sjs_skip_ws(choices_json, choices_len, ke);
        if (pos >= choices_len || choices_json[pos] != ':') {
            ssb_free(&sb);
            set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
            return false;
        }
        pos = sjs_skip_ws(choices_json, choices_len, pos + 1u);
        if (pos >= choices_len || choices_json[pos] != '"' ||
            !sjs_read_str(choices_json, choices_len, pos, v, sizeof(v), &ve) || !is_valid_skin_id(v)) {
            ssb_free(&sb);
            set_err(err_code, err_code_cap, NULL, 0, "BAD_MSG", NULL);
            return false;
        }
        if (!first) ssb_char(&sb, ',');
        first = false;
        ssb_json_str(&sb, k);
        ssb_char(&sb, ':');
        ssb_json_str(&sb, v);
        pos = sjs_skip_ws(choices_json, choices_len, ve);
        if (pos < choices_len && choices_json[pos] == ',') pos = sjs_skip_ws(choices_json, choices_len, pos + 1u);
    }
    ssb_char(&sb, '}');
    if (out_json) *out_json = sb.data;
    else ssb_free(&sb);
    return true;
}

/* =========================================================================
 * 5. room.card Validation (Cross-Period Roster + Look Fits)
 * ========================================================================= */

static bool is_valid_char_id_fmt(const char *s) {
    if (!s || strncmp(s, "char_", 5u) != 0) return false;
    size_t len = strlen(s);
    if (len < 8u || len > 48u) return false;
    const char *p = s + 5;
    if (p[0] == 'x' && p[1] == '_') {
        for (p += 2; *p; p++) {
            if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-') return false;
        }
        return true;
    }
    if (!isdigit((unsigned char)*p)) return false;
    while (isdigit((unsigned char)*p)) p++;
    if (*p != '_' || p[1] == '\0') return false;
    for (p++; *p; p++) {
        if (!isalnum((unsigned char)*p) && *p != '_') return false;
    }
    return true;
}

SH_API bool sh_settings_card_char_allowed(const ShSettingsCatalog *cat, const char *char_id) {
    if (!char_id || !char_id[0]) return true;
    if (!is_valid_char_id_fmt(char_id)) return false;
    if (!cat || cat->card_chars.count == 0u) return true;
    return strset_has(&cat->card_chars, char_id);
}

SH_API bool sh_settings_card_avatar_allowed(const ShSettingsCatalog *cat, const char *avatar_id) {
    if (!avatar_id || !avatar_id[0]) return true;
    if (strncmp(avatar_id, "avatar_", 7u) == 0 && is_valid_id(avatar_id)) return true;
    return sh_settings_card_char_allowed(cat, avatar_id);
}

SH_API bool sh_settings_card_look_fits(const char *char_id, const char *look) {
    if (!look || !look[0]) return true;
    if (!char_id || !char_id[0]) return false;
    if (strcmp(look, "e1") == 0) return true;
    size_t clen = strlen(char_id);
    if (strncmp(look, char_id, clen) == 0 &&
        (look[clen] == '@' || look[clen] == '#' || look[clen] == '_')) {
        return true;
    }
    return false;
}

/* =========================================================================
 * 5b. Vanilla KITTED_CHARS (exact parity with server/sim/content/kits/index.js)
 * ========================================================================= */

static const char *const SH_DIY_KITTED_CHARS[134] = {
    "char_600_cpione", "char_601_cguard", "char_602_cdfend", "char_603_csnipe", "char_604_ccast", "char_605_cmedic",
    "char_606_csuppo", "char_607_cspec", "char_609_acguad", "char_617_sharp2", "char_615_acspec", "char_613_acmedc",
    "char_610_acfend", "char_608_acpion", "char_611_acnipe", "char_612_accast", "char_614_acsupo", "char_112_siege",
    "char_010_chen", "char_4009_irene", "char_188_helage", "char_147_shining", "char_179_cgbird", "char_362_saga",
    "char_180_amgoat", "char_2013_cerber", "char_4027_heyak", "char_197_poca", "char_2012_typhon", "char_4138_narant",
    "char_4133_logos", "char_4204_mantra", "char_4226_veen", "char_4121_zuole", "char_2024_chyue", "char_017_huang",
    "char_340_shwaz", "char_4055_bgsnow", "char_134_ifrit", "char_4229_aphris", "char_4080_lin", "char_2014_nian",
    "char_1044_hsgma2", "char_4235_thumpy", "char_416_zumama", "char_4065_judge", "char_2025_shu", "char_485_pallas",
    "char_4011_lessng", "char_4037_demetr", "char_113_cqbw", "char_300_phenxi", "char_1035_wisdel", "char_293_thorns",
    "char_1050_chen3", "char_1043_leizi2", "char_4098_vvana", "char_1051_headb2", "char_4088_hodrer", "char_1013_chen2",
    "char_4117_ray", "char_4132_ascln", "char_1034_jesca2", "char_4230_mcnist", "char_003_kalts", "char_479_sleach",
    "char_4228_closur", "char_377_gdglow", "char_225_haak", "char_250_phatom", "char_1502_crosly", "char_322_lmlee",
    "char_400_weedy", "char_2027_wang", "char_4048_doroth", "char_1015_aglna2", "char_4046_ebnhlz", "char_248_mgllan",
    "char_2023_ling", "char_4195_radian", "char_1031_slent2", "char_4202_haruka", "char_1042_phatm2", "char_4072_ironmn",
    "char_4212_nasti", "char_450_necras", "char_1052_kalts2", "char_4179_monstr", "char_4231_clemnt", "char_4247_oxi",
    "char_4244_tocka", "char_4246_dminon", "char_4141_marcil", "char_4182_oblvns", "char_4217_makoto", "char_1029_yato2",
    "char_1048_orchd2", "char_456_ash", "char_4123_ela", "char_136_hsguma", "char_172_svrash", "char_213_mostma",
    "char_245_cello", "char_291_aglina", "char_332_archet", "char_391_rosmon", "char_420_flamtl", "char_423_blemsh",
    "char_426_billro", "char_427_vigil", "char_430_fartth", "char_1014_nearl2", "char_1020_reed2", "char_1026_gvial2",
    "char_1038_whitw2", "char_1045_svash2", "char_1046_sbell2", "char_1047_halo2", "char_2015_dusk", "char_4010_etlchi",
    "char_4039_horn", "char_4064_mlynar", "char_4082_qiubai", "char_4146_nymph", "char_103_angel", "char_222_bpipe",
    "char_311_mudrok", "char_1028_texas2", "char_1032_excu2", "char_1033_swire2", "char_1041_angel2", "char_4056_titi",
    "char_4087_ines", "char_4194_rmixer",
};

SH_API bool sh_settings_is_kitted_char(const char *char_id) {
    if (!char_id || !char_id[0]) return false;
    for (size_t i = 0u; i < sizeof(SH_DIY_KITTED_CHARS) / sizeof(SH_DIY_KITTED_CHARS[0]); i++) {
        if (strcmp(SH_DIY_KITTED_CHARS[i], char_id) == 0) return true;
    }
    return false;
}

SH_API char *sh_settings_diy_kitted_json_alloc(size_t *out_len) {
    SStrBuf sb = {0};
    ssb_char(&sb, '[');
    size_t n = sizeof(SH_DIY_KITTED_CHARS) / sizeof(SH_DIY_KITTED_CHARS[0]);
    for (size_t i = 0u; i < n; i++) {
        if (i > 0u) ssb_char(&sb, ',');
        ssb_json_str(&sb, SH_DIY_KITTED_CHARS[i]);
    }
    ssb_char(&sb, ']');
    if (sb.oom) { ssb_free(&sb); return NULL; }
    if (out_len) *out_len = sb.len;
    return sb.data;
}

/* =========================================================================
 * 6. Live Language Packs (/packs/index.json & /packs/<id>/<file>)
 * ========================================================================= */

static bool pack_id_safe(const char *id) {
    if (!id || !id[0]) return false;
    for (const unsigned char *p = (const unsigned char *)id; *p; p++) {
        unsigned char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

typedef struct {
    char  id[48];
    char  lang[32];
    char *entry_json;
} ShPackEntryTmp;

static int cmp_pack_tmp(const void *a, const void *b) {
    return strcmp(((const ShPackEntryTmp *)a)->id, ((const ShPackEntryTmp *)b)->id);
}

static bool lang_code_valid_lower(const char *s) {
    if (!s || !s[0] || strlen(s) < 2u || strlen(s) > 16u) return false;
    bool has_dash = false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c == '-') {
            if (p == (const unsigned char *)s || has_dash) return false;
            has_dash = true;
        } else if (!has_dash) {
            if (!(c >= 'a' && c <= 'z')) return false;
        } else {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
        }
    }
    return true;
}

static bool json_is_valid_object_strict(const uint8_t *raw, size_t len) {
    if (!raw || len < 2u) return false;
    size_t p = sjs_skip_ws(raw, len, 0u);
    if (p >= len || raw[p] != '{') return false;
    p = sjs_skip_ws(raw, len, p + 1u);
    while (p < len && raw[p] != '}') {
        if (raw[p] != '"') return false;
        size_t np = 0u;
        char ktmp[128];
        if (!sjs_read_str(raw, len, p, ktmp, sizeof(ktmp), &np)) return false;
        p = sjs_skip_ws(raw, len, np);
        if (p >= len || raw[p] != ':') return false;
        p = sjs_skip_ws(raw, len, p + 1u);
        if (p >= len) return false;
        size_t ve = sjs_skip_val(raw, len, p);
        if (ve <= p || ve > len) return false;
        p = sjs_skip_ws(raw, len, ve);
        if (p < len && raw[p] == ',') {
            p = sjs_skip_ws(raw, len, p + 1u);
            if (p >= len || raw[p] == '}') return false;
        } else if (p < len && raw[p] != '}') {
            return false;
        }
    }
    if (p >= len || raw[p] != '}') return false;
    p = sjs_skip_ws(raw, len, p + 1u);
    return p == len;
}

SH_API int32_t sh_packs_emit_index_json(const char *public_dir, const char *packs_dir,
                                        char *out_buf, size_t out_cap) {
    if (!out_buf || out_cap < 32u) return -1;
    ShPackEntryTmp entries[128];
    size_t cnt = 0u;

    /* 1. Scan public/i18n/<lang>.json FIRST (single-file packs take precedence for a lang) */
    if (public_dir && public_dir[0]) {
        char idir[PATH_MAX + 32];
        snprintf(idir, sizeof(idir), "%s/i18n", public_dir);
        DIR *d = opendir(idir);
        if (d) {
            struct dirent *ent;
            while ((ent = readdir(d)) != NULL && cnt < 128u) {
                const char *n = ent->d_name;
                size_t nl = strlen(n);
                if (n[0] == '.' || nl <= 5u || strcmp(n + nl - 5u, ".json") != 0) continue;
                char lang[48];
                if (nl - 5u >= sizeof(lang)) continue;
                memcpy(lang, n, nl - 5u);
                lang[nl - 5u] = '\0';
                if (!lang_code_valid_lower(lang) || strcmp(lang, "zh") == 0) continue;
                char full[PATH_MAX + 64];
                snprintf(full, sizeof(full), "%s/%s", idir, n);
                size_t flen = 0;
                uint8_t *raw = s_read_file(full, &flen);
                if (!raw || !json_is_valid_object_strict(raw, flen)) {
                    free(raw);
                    continue;
                }
                char label[96];
                snprintf(label, sizeof(label), "%s", lang);
                const uint8_t *mv = NULL; size_t mvl = 0;
                if (sjs_find_key(raw, flen, "_meta", &mv, &mvl) || sjs_find_key(raw, flen, "meta", &mv, &mvl)) {
                    const uint8_t *nv = NULL; size_t nvl = 0;
                    if (sjs_find_key(mv, mvl, "name", &nv, &nvl) || sjs_find_key(mv, mvl, "label", &nv, &nvl)) {
                        sjs_read_str(nv, nvl, 0, label, sizeof(label), NULL);
                    }
                }
                free(raw);
                SStrBuf esb = {0};
                ssb_lit(&esb, "{\"id\":");
                ssb_json_str(&esb, lang);
                ssb_lit(&esb, ",\"type\":\"lang\",\"lang\":");
                ssb_json_str(&esb, lang);
                ssb_lit(&esb, ",\"name\":");
                ssb_json_str(&esb, label);
                ssb_lit(&esb, ",\"files\":{\"ui\":");
                char u[128];
                snprintf(u, sizeof(u), "/i18n/%s", n);
                ssb_json_str(&esb, u);
                ssb_lit(&esb, "}}");
                if (!esb.oom) {
                    snprintf(entries[cnt].id, sizeof(entries[cnt].id), "%.47s", lang);
                    snprintf(entries[cnt].lang, sizeof(entries[cnt].lang), "%.31s", lang);
                    entries[cnt].entry_json = esb.data;
                    cnt++;
                } else {
                    ssb_free(&esb);
                }
            }
            closedir(d);
        }
    }

    /* 2. Scan packs/<id>/pack.json (skip duplicate lang or id) */
    if (packs_dir && packs_dir[0]) {
        DIR *d = opendir(packs_dir);
        if (d) {
            struct dirent *ent;
            while ((ent = readdir(d)) != NULL && cnt < 128u) {
                const char *id = ent->d_name;
                if (id[0] == '.' || !pack_id_safe(id)) continue;
                char mp[PATH_MAX + 64];
                snprintf(mp, sizeof(mp), "%s/%s/pack.json", packs_dir, id);
                size_t flen = 0;
                uint8_t *raw = s_read_file(mp, &flen);
                if (!raw) continue;
                char ptype[32] = "", lang[32] = "", name[96] = "";
                const uint8_t *v = NULL; size_t vl = 0;
                if (sjs_find_key(raw, flen, "type", &v, &vl)) sjs_read_str(v, vl, 0, ptype, sizeof(ptype), NULL);
                if (sjs_find_key(raw, flen, "lang", &v, &vl)) sjs_read_str(v, vl, 0, lang, sizeof(lang), NULL);
                if (sjs_find_key(raw, flen, "name", &v, &vl)) sjs_read_str(v, vl, 0, name, sizeof(name), NULL);
                const uint8_t *fv = NULL; size_t fvl = 0;
                bool has_files = sjs_find_key(raw, flen, "files", &fv, &fvl) && fvl >= 2u && fv[0] == '{';
                if (strcmp(ptype, "lang") != 0 || !lang[0] || !lang_code_valid_lower(lang) ||
                    strcmp(lang, "zh") == 0 || !has_files) {
                    free(raw);
                    continue;
                }
                bool dup = false;
                for (size_t i = 0u; i < cnt; i++) {
                    if (strcmp(entries[i].id, id) == 0 || strcmp(entries[i].lang, lang) == 0) { dup = true; break; }
                }
                if (dup) { free(raw); continue; }
                /* Build normalized files object with /packs/<id>/<rel> URLs */
                SStrBuf fsb = {0};
                ssb_char(&fsb, '{');
                bool ffirst = true;
                bool has_ui = false;
                size_t fpos = sjs_skip_ws(fv, fvl, 1u);
                while (fpos < fvl && fv[fpos] != '}') {
                    char role[48] = "", rel[192] = "";
                    size_t nextp = 0;
                    if (!sjs_read_str(fv, fvl, fpos, role, sizeof(role), &nextp)) break;
                    fpos = sjs_skip_ws(fv, fvl, nextp);
                    if (fpos >= fvl || fv[fpos] != ':') break;
                    fpos = sjs_skip_ws(fv, fvl, fpos + 1u);
                    size_t ve = sjs_skip_val(fv, fvl, fpos);
                    if (fv[fpos] == '"' && sjs_read_str(fv, fvl, fpos, rel, sizeof(rel), NULL) &&
                        rel[0] && !strstr(rel, "..") && rel[0] != '/') {
                        if (strcmp(role, "ui") == 0) has_ui = true;
                        char u[384];
                        snprintf(u, sizeof(u), "/packs/%s/%s", id, rel);
                        if (!ffirst) ssb_char(&fsb, ',');
                        ffirst = false;
                        ssb_json_str(&fsb, role);
                        ssb_char(&fsb, ':');
                        ssb_json_str(&fsb, u);
                    }
                    fpos = sjs_skip_ws(fv, fvl, ve);
                    if (fpos < fvl && fv[fpos] == ',') fpos = sjs_skip_ws(fv, fvl, fpos + 1u);
                }
                ssb_char(&fsb, '}');
                free(raw);
                if (!has_ui || fsb.oom) { ssb_free(&fsb); continue; }

                SStrBuf esb = {0};
                ssb_lit(&esb, "{\"id\":");
                ssb_json_str(&esb, id);
                ssb_lit(&esb, ",\"type\":\"lang\",\"lang\":");
                ssb_json_str(&esb, lang);
                ssb_lit(&esb, ",\"name\":");
                ssb_json_str(&esb, name[0] ? name : id);
                ssb_lit(&esb, ",\"files\":");
                ssb_append(&esb, fsb.data, fsb.len);
                ssb_char(&esb, '}');
                ssb_free(&fsb);
                if (!esb.oom) {
                    snprintf(entries[cnt].id, sizeof(entries[cnt].id), "%.47s", id);
                    snprintf(entries[cnt].lang, sizeof(entries[cnt].lang), "%.31s", lang);
                    entries[cnt].entry_json = esb.data;
                    cnt++;
                } else {
                    ssb_free(&esb);
                }
            }
            closedir(d);
        }
    }

    if (cnt > 1u) qsort(entries, cnt, sizeof(entries[0]), cmp_pack_tmp);

    SStrBuf sb = {0};
    ssb_lit(&sb, "{\"version\":1,\"app\":\"0.4.1\",\"packs\":[");
    for (size_t i = 0u; i < cnt; i++) {
        if (i > 0u) ssb_char(&sb, ',');
        ssb_append(&sb, entries[i].entry_json, strlen(entries[i].entry_json));
        free(entries[i].entry_json);
    }
    ssb_lit(&sb, "]}");
    int32_t ret = -1;
    if (!sb.oom && sb.len < out_cap) {
        memcpy(out_buf, sb.data, sb.len + 1u);
        ret = (int32_t)sb.len;
    }
    ssb_free(&sb);
    return ret;
}

SH_API bool sh_packs_resolve_file(const char *public_dir, const char *packs_dir,
                                  const char *pack_id, const char *rel,
                                  char *out_abs, size_t out_cap) {
    (void)public_dir;
    if (!packs_dir || !packs_dir[0] || !pack_id_safe(pack_id) || !rel || !rel[0]) return false;
    if (strstr(rel, "..") != NULL || rel[0] == '/' || rel[0] == '.') return false;
    char mp[PATH_MAX + 64];
    snprintf(mp, sizeof(mp), "%s/%s/pack.json", packs_dir, pack_id);
    size_t flen = 0;
    uint8_t *raw = s_read_file(mp, &flen);
    if (!raw) return false;
    char ptype[32] = "";
    const uint8_t *v = NULL; size_t vl = 0;
    if (!sjs_find_key(raw, flen, "type", &v, &vl) || !sjs_read_str(v, vl, 0, ptype, sizeof(ptype), NULL) ||
        strcmp(ptype, "lang") != 0) {
        free(raw);
        return false;
    }
    /* Only serve files explicitly named inside pack.json "files": { ... } */
    bool listed = false;
    const uint8_t *fv = NULL; size_t fvl = 0;
    if (sjs_find_key(raw, flen, "files", &fv, &fvl) && fvl >= 2u && fv[0] == '{') {
        size_t fpos = sjs_skip_ws(fv, fvl, 1u);
        while (fpos < fvl && fv[fpos] != '}') {
            char role[48] = "", fbuf[192] = "";
            size_t nextp = 0;
            if (!sjs_read_str(fv, fvl, fpos, role, sizeof(role), &nextp)) break;
            fpos = sjs_skip_ws(fv, fvl, nextp);
            if (fpos >= fvl || fv[fpos] != ':') break;
            fpos = sjs_skip_ws(fv, fvl, fpos + 1u);
            size_t ve = sjs_skip_val(fv, fvl, fpos);
            if (fv[fpos] == '"' && sjs_read_str(fv, fvl, fpos, fbuf, sizeof(fbuf), NULL) &&
                strcmp(fbuf, rel) == 0) {
                listed = true;
                break;
            }
            fpos = sjs_skip_ws(fv, fvl, ve);
            if (fpos < fvl && fv[fpos] == ',') fpos = sjs_skip_ws(fv, fvl, fpos + 1u);
        }
    }
    free(raw);
    if (!listed) return false;
    int n = snprintf(out_abs, out_cap, "%s/%s/%s", packs_dir, pack_id, rel);
    if (n <= 0 || (size_t)n >= out_cap) return false;
    struct stat st;
    return (stat(out_abs, &st) == 0 && S_ISREG(st.st_mode));
}
