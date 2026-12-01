/* src/core/combat_wire.c — Pure C23 Shared Read-Only GameData Registry &
 *                          Direct Linear-Memory Combat Wire Frame Streamer */

#include "stronghold/sh_wire.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Ultra-Fast Overflow-Safe JSON Buffer Writer (Zero Heap Allocations)
 * ========================================================================= */

typedef struct ShBuf {
    char  *out;
    size_t cap;
    size_t pos;
} ShBuf;

static const char SH_DIGITS2[200] =
    "0001020304050607080910111213141516171819"
    "2021222324252627282930313233343536373839"
    "4041424344454647484950515253545556575859"
    "6061626364656667686970717273747576777879"
    "8081828384858687888990919293949596979899";

static const char SH_HEX[16] = "0123456789abcdef";

static inline void buf_init(ShBuf *b, char *out, size_t cap) {
    b->out = out;
    b->cap = cap;
    b->pos = 0;
}

static inline size_t buf_finish(ShBuf *b) {
    if (b->out && b->cap > 0) {
        b->out[b->pos < b->cap ? b->pos : (b->cap - 1)] = '\0';
    }
    return b->pos;
}

static inline void buf_char(ShBuf *b, char c) {
    if (b->out && b->pos + 1 < b->cap) {
        b->out[b->pos] = c;
    }
    b->pos++;
}

static inline void buf_raw(ShBuf *b, const char *s, size_t n) {
    if (b->out && b->pos + 1 < b->cap) {
        size_t avail = (b->cap - 1) - b->pos;
        size_t copy = n < avail ? n : avail;
        memcpy(b->out + b->pos, s, copy);
    }
    b->pos += n;
}

#define BUF_LIT(b, lit) buf_raw((b), (lit), sizeof(lit) - 1)

static void buf_json_str(ShBuf *b, const char *s) {
    if (!s) {
        BUF_LIT(b, "\"\"");
        return;
    }
    /* Fast scan: check if escaping is needed */
    const unsigned char *p = (const unsigned char *)s;
    bool needs_esc = false;
    while (*p) {
        unsigned char c = *p;
        if (c < 0x20u || c == '"' || c == '\\') {
            needs_esc = true;
            break;
        }
        p++;
    }
    if (!needs_esc) {
        size_t n = (size_t)((const char *)p - s);
        if (b->out && b->pos + n + 3 <= b->cap) {
            char *dst = b->out + b->pos;
            dst[0] = '"';
            memcpy(dst + 1, s, n);
            dst[n + 1] = '"';
            b->pos += n + 2;
            return;
        }
        buf_char(b, '"');
        buf_raw(b, s, n);
        buf_char(b, '"');
        return;
    }

    buf_char(b, '"');
    for (p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c == '"') { BUF_LIT(b, "\\\""); }
        else if (c == '\\') { BUF_LIT(b, "\\\\"); }
        else if (c == '\b') { BUF_LIT(b, "\\b"); }
        else if (c == '\f') { BUF_LIT(b, "\\f"); }
        else if (c == '\n') { BUF_LIT(b, "\\n"); }
        else if (c == '\r') { BUF_LIT(b, "\\r"); }
        else if (c == '\t') { BUF_LIT(b, "\\t"); }
        else if (c < 0x20u) {
            char esc[6] = { '\\', 'u', '0', '0', SH_HEX[c >> 4], SH_HEX[c & 0x0Fu] };
            buf_raw(b, esc, 6);
        } else {
            buf_char(b, (char)c);
        }
    }
    buf_char(b, '"');
}

static inline void buf_u64(ShBuf *b, uint64_t v) {
    char tmp[24];
    char *p = tmp + sizeof(tmp);
    while (v >= 100u) {
        uint32_t rem = (uint32_t)(v % 100u);
        v /= 100u;
        p -= 2;
        p[0] = SH_DIGITS2[rem * 2u];
        p[1] = SH_DIGITS2[rem * 2u + 1u];
    }
    if (v >= 10u) {
        p -= 2;
        p[0] = SH_DIGITS2[v * 2u];
        p[1] = SH_DIGITS2[v * 2u + 1u];
    } else {
        *--p = (char)('0' + v);
    }
    buf_raw(b, p, (size_t)((tmp + sizeof(tmp)) - p));
}

static inline void buf_i64(ShBuf *b, int64_t v) {
    if (v < 0) {
        buf_char(b, '-');
        /* Avoid UB on INT64_MIN */
        uint64_t u = (uint64_t)(-(v + 1)) + 1u;
        buf_u64(b, u);
    } else {
        buf_u64(b, (uint64_t)v);
    }
}

static inline void buf_r1(ShBuf *b, double x) {
    if (!isfinite(x) || fabs(x) > 1e14) {
        buf_char(b, '0');
        return;
    }
    int64_t scaled = (int64_t)floor(x * 10.0 + 0.5);
    if (scaled == 0) {
        buf_char(b, '0');
        return;
    }
    uint64_t u;
    if (scaled < 0) {
        buf_char(b, '-');
        u = (uint64_t)(-scaled);
    } else {
        u = (uint64_t)scaled;
    }
    uint64_t whole = u / 10u;
    uint32_t frac  = (uint32_t)(u % 10u);
    buf_u64(b, whole);
    if (frac != 0u) {
        char f[2] = { '.', (char)('0' + frac) };
        buf_raw(b, f, 2);
    }
}

static inline void buf_r2(ShBuf *b, double x) {
    if (!isfinite(x) || fabs(x) > 1e14) {
        buf_char(b, '0');
        return;
    }
    int64_t scaled = (int64_t)floor(x * 100.0 + 0.5);
    if (scaled == 0) {
        buf_char(b, '0');
        return;
    }
    uint64_t u;
    if (scaled < 0) {
        buf_char(b, '-');
        u = (uint64_t)(-scaled);
    } else {
        u = (uint64_t)scaled;
    }
    uint64_t whole = u / 100u;
    uint32_t frac  = (uint32_t)(u % 100u);
    buf_u64(b, whole);
    if (frac != 0u) {
        if ((frac % 10u) == 0u) {
            char f[2] = { '.', (char)('0' + (frac / 10u)) };
            buf_raw(b, f, 2);
        } else {
            char f[3] = { '.', SH_DIGITS2[frac * 2u], SH_DIGITS2[frac * 2u + 1u] };
            buf_raw(b, f, 3);
        }
    }
}

static inline void buf_r3(ShBuf *b, double x) {
    if (!isfinite(x) || fabs(x) > 1e13) {
        buf_char(b, '0');
        return;
    }
    int64_t scaled = (int64_t)floor(x * 1000.0 + 0.5);
    if (scaled == 0) {
        buf_char(b, '0');
        return;
    }
    uint64_t u;
    if (scaled < 0) {
        buf_char(b, '-');
        u = (uint64_t)(-scaled);
    } else {
        u = (uint64_t)scaled;
    }
    uint64_t whole = u / 1000u;
    uint32_t frac  = (uint32_t)(u % 1000u);
    buf_u64(b, whole);
    if (frac != 0u) {
        uint32_t d1 = frac / 100u;
        uint32_t d2 = (frac / 10u) % 10u;
        uint32_t d3 = frac % 10u;
        char f[4] = { '.', (char)('0' + d1), (char)('0' + d2), (char)('0' + d3) };
        size_t flen = d3 ? 4u : (d2 ? 3u : 2u);
        buf_raw(b, f, flen);
    }
}

static inline int64_t round_i64_nonneg(double x) {
    if (!isfinite(x) || x <= 0.0) return 0;
    if (x > 1e15) return (int64_t)1e15;
    return (int64_t)floor(x + 0.5);
}

static inline int64_t floor_i64(double x) {
    if (!isfinite(x)) return 0;
    if (x > 1e15) return (int64_t)1e15;
    if (x < -1e15) return -(int64_t)1e15;
    return (int64_t)floor(x);
}

/* =========================================================================
 * A. Shared Immutable GameData Registry
 * ========================================================================= */

static inline uint32_t gd_fnv1a(const char *s) {
    uint32_t h = 2166136261u;
    if (!s) return h;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint32_t)(*p);
        h *= 16777619u;
    }
    return h ? h : 1u;
}

static inline uint32_t gd_hash_i32(int32_t k) {
    uint32_t u = (uint32_t)k;
    u ^= u >> 16;
    u *= 0x85ebca6bu;
    u ^= u >> 13;
    return u;
}

static uint32_t next_pow2_u32(uint32_t n) {
    if (n < 16u) return 16u;
    n--;
    n |= n >> 1;
    n |= n >> 2;
    n |= n >> 4;
    n |= n >> 8;
    n |= n >> 16;
    return n + 1u;
}

static bool gd_rehash(ShGameData *gd, uint32_t new_ht_cap) {
    uint32_t *sh = (uint32_t *)calloc(new_ht_cap, sizeof(uint32_t));
    int32_t  *ss = (int32_t *)malloc(new_ht_cap * sizeof(int32_t));
    int32_t  *ik = (int32_t *)malloc(new_ht_cap * sizeof(int32_t));
    int32_t  *is = (int32_t *)malloc(new_ht_cap * sizeof(int32_t));
    if (!sh || !ss || !ik || !is) {
        free(sh); free(ss); free(ik); free(is);
        return false;
    }
    for (uint32_t i = 0; i < new_ht_cap; i++) {
        ss[i] = -1;
        is[i] = -1;
    }
    uint32_t mask = new_ht_cap - 1u;
    for (int32_t i = 0; i < gd->count; i++) {
        const ShUnitDefEntry *e = &gd->entries[i];
        uint32_t h = gd_fnv1a(e->id_str);
        uint32_t slot = h & mask;
        while (ss[slot] >= 0) slot = (slot + 1u) & mask;
        sh[slot] = h;
        ss[slot] = i;

        uint32_t islot = gd_hash_i32(e->def_id) & mask;
        while (is[islot] >= 0) islot = (islot + 1u) & mask;
        ik[islot] = e->def_id;
        is[islot] = i;
    }
    free(gd->str_hashes);
    free(gd->str_slots);
    free(gd->id_keys);
    free(gd->id_slots);
    gd->str_hashes = sh;
    gd->str_slots  = ss;
    gd->str_mask   = mask;
    gd->id_keys    = ik;
    gd->id_slots   = is;
    gd->id_mask    = mask;
    return true;
}

ShGameData *sh_gd_create(int32_t initial_cap) {
    ShGameData *gd = (ShGameData *)calloc(1, sizeof(ShGameData));
    if (!gd) return NULL;
    int32_t cap = initial_cap > 8 ? initial_cap : 64;
    gd->entries = (ShUnitDefEntry *)calloc((size_t)cap, sizeof(ShUnitDefEntry));
    if (!gd->entries) {
        free(gd);
        return NULL;
    }
    gd->cap = cap;
    uint32_t ht_cap = next_pow2_u32((uint32_t)cap * 2u);
    if (!gd_rehash(gd, ht_cap)) {
        free(gd->entries);
        free(gd);
        return NULL;
    }
    return gd;
}

void sh_gd_destroy(ShGameData *gd) {
    if (!gd) return;
    free(gd->entries);
    free(gd->str_hashes);
    free(gd->str_slots);
    free(gd->id_keys);
    free(gd->id_slots);
    free(gd);
}

int32_t sh_gd_count(const ShGameData *gd) {
    return gd ? gd->count : 0;
}

int32_t sh_gd_find_unit(const ShGameData *gd, const char *id_str) {
    if (!gd || !id_str || !id_str[0] || !gd->str_slots) return -1;
    uint32_t h = gd_fnv1a(id_str);
    uint32_t mask = gd->str_mask;
    uint32_t slot = h & mask;
    for (;;) {
        int32_t idx = gd->str_slots[slot];
        if (idx < 0) return -1;
        if (gd->str_hashes[slot] == h && strcmp(gd->entries[idx].id_str, id_str) == 0) {
            return gd->entries[idx].def_id;
        }
        slot = (slot + 1u) & mask;
    }
}

const ShUnitDefEntry *sh_gd_get_unit(const ShGameData *gd, int32_t def_id) {
    if (!gd || gd->count <= 0) return NULL;
    /* Ultra-fast O(1) direct checks for sequential 0-based or 1-based IDs */
    if (def_id >= 0 && def_id < gd->count && gd->entries[def_id].def_id == def_id) {
        return &gd->entries[def_id];
    }
    if (def_id > 0 && (def_id - 1) < gd->count && gd->entries[def_id - 1].def_id == def_id) {
        return &gd->entries[def_id - 1];
    }
    if (!gd->id_slots) return NULL;
    uint32_t mask = gd->id_mask;
    uint32_t slot = gd_hash_i32(def_id) & mask;
    for (;;) {
        int32_t idx = gd->id_slots[slot];
        if (idx < 0) return NULL;
        if (gd->id_keys[slot] == def_id) return &gd->entries[idx];
        slot = (slot + 1u) & mask;
    }
}

int32_t sh_gd_register_unit(ShGameData *gd, const ShUnitDefEntry *entry) {
    if (!gd || !entry || !entry->id_str[0]) return -1;

    /* Check if id_str already exists -> update in place */
    uint32_t h = gd_fnv1a(entry->id_str);
    uint32_t mask = gd->str_mask;
    uint32_t sslot = h & mask;
    while (gd->str_slots[sslot] >= 0) {
        int32_t idx = gd->str_slots[sslot];
        if (gd->str_hashes[sslot] == h && strcmp(gd->entries[idx].id_str, entry->id_str) == 0) {
            int32_t keep_id = (entry->def_id >= 0) ? entry->def_id : gd->entries[idx].def_id;
            int32_t old_id = gd->entries[idx].def_id;
            gd->entries[idx] = *entry;
            gd->entries[idx].def_id = keep_id;
            gd->entries[idx].id_str[SH_UNIT_ID_MAX - 1] = '\0';
            if (gd->entries[idx].rel_range_count > SH_MAX_RANGE_CELLS)
                gd->entries[idx].rel_range_count = SH_MAX_RANGE_CELLS;
            if (gd->entries[idx].rel_range_count < 0)
                gd->entries[idx].rel_range_count = 0;
            if (gd->entries[idx].bond_count > SH_UNIT_MAX_BONDS)
                gd->entries[idx].bond_count = SH_UNIT_MAX_BONDS;
            if (keep_id != old_id) {
                (void)gd_rehash(gd, gd->id_mask + 1u);
            }
            return keep_id;
        }
        sslot = (sslot + 1u) & mask;
    }

    /* Grow entry arena if needed */
    if (gd->count >= gd->cap) {
        int32_t new_cap = gd->cap * 2;
        ShUnitDefEntry *ne = (ShUnitDefEntry *)realloc(gd->entries, (size_t)new_cap * sizeof(ShUnitDefEntry));
        if (!ne) return -1;
        gd->entries = ne;
        gd->cap = new_cap;
    }

    /* Rehash if load > 50% */
    if ((uint32_t)(gd->count + 1) * 2u > (gd->str_mask + 1u)) {
        if (!gd_rehash(gd, (gd->str_mask + 1u) * 2u)) return -1;
    }

    int32_t idx = gd->count++;
    ShUnitDefEntry *dst = &gd->entries[idx];
    *dst = *entry;
    dst->id_str[SH_UNIT_ID_MAX - 1] = '\0';
    if (dst->def_id < 0) {
        dst->def_id = idx + 1;
    }
    if (dst->rel_range_count > SH_MAX_RANGE_CELLS) dst->rel_range_count = SH_MAX_RANGE_CELLS;
    if (dst->rel_range_count < 0) dst->rel_range_count = 0;
    if (dst->bond_count > SH_UNIT_MAX_BONDS) dst->bond_count = SH_UNIT_MAX_BONDS;

    /* Insert into string hash table */
    mask = gd->str_mask;
    sslot = h & mask;
    while (gd->str_slots[sslot] >= 0) sslot = (sslot + 1u) & mask;
    gd->str_hashes[sslot] = h;
    gd->str_slots[sslot]  = idx;

    /* Insert into def_id hash table */
    uint32_t imask = gd->id_mask;
    uint32_t islot = gd_hash_i32(dst->def_id) & imask;
    while (gd->id_slots[islot] >= 0) {
        if (gd->id_keys[islot] == dst->def_id) break;
        islot = (islot + 1u) & imask;
    }
    gd->id_keys[islot]  = dst->def_id;
    gd->id_slots[islot] = idx;

    return dst->def_id;
}

int32_t sh_gd_spawn_ally_into_battle(const ShGameData *gd, ShBattle *b,
                                     int32_t def_id, int32_t player_idx,
                                     ShUnitKind kind, int32_t board_r,
                                     int32_t board_c, ShDir dir, bool ground) {
    if (!gd || !b) return -1;
    const ShUnitDefEntry *def = sh_gd_get_unit(gd, def_id);
    if (!def) return -1;
    const ShSkill *sk = def->skill.enabled ? &def->skill : NULL;
    int32_t slot = sh_battle_add_ally(
        b, player_idx, kind, board_r, board_c, dir, ground,
        &def->base, &def->profile, sk,
        def->rel_range_count > 0 ? def->rel_range_rc : NULL,
        def->rel_range_count);
    if (slot >= 0 && slot < b->unit_count) {
        b->units[slot].def_id = def->def_id;
    }
    return slot;
}

/* =========================================================================
 * B. Unit Flags (UF) & Animation State (ANIM) — Read-Only & Thread-Safe
 * ========================================================================= */

static inline bool unit_skill_active_ro(const ShBattle *b, const ShUnit *u) {
    return u->ally_idx >= 0 && b->ally_ranges &&
           b->ally_ranges[u->ally_idx].skill.active;
}

uint32_t sh_wire_unit_flags(const ShBattle *b, const ShUnit *u) {
    if (!b || !u) return 0u;
    const ShUnitStats *s = u->has_stats ? &u->s : NULL;
    uint64_t f = s ? s->flags : 0u;
    uint32_t uf = 0u;

    if (u->side == SH_SIDE_ENEMY) {
        if (u->blocked_by >= 0) uf |= SH_UF_BLOCKED;
    } else {
        if (u->blocking_count > 0) uf |= SH_UF_BLOCKED;
    }
    if ((f & SH_FLAG_STUN) && !(f & (SH_FLAG_FREEZE | SH_FLAG_SLEEP))) uf |= SH_UF_STUNNED;
    if (f & SH_FLAG_FREEZE)       uf |= SH_UF_FROZEN;
    bool has_camou = (f & SH_FLAG_CAMOU) != 0u;
    bool has_stealth = ((f & SH_FLAG_STEALTH) != 0u) &&
                       ((f & (SH_FLAG_REVEAL | SH_FLAG_STEALTH_OFF)) == 0u) &&
                       (u->side != SH_SIDE_ENEMY || u->blocked_by < 0);
    if (has_camou || has_stealth) {
        uf |= SH_UF_STEALTH;
    }
    if (unit_skill_active_ro(b, u)) uf |= SH_UF_SKILL;
    bool has_shield = (s && s->shield > 0.0);
    if (!has_shield && u->buff_count > 0 && b->buff_pool) {
        for (int32_t bi = 0; bi < u->buff_count && bi < SH_MAX_BUFFS_PER_UNIT; bi++) {
            int16_t bid = u->buff_ids[bi];
            if (bid >= 0 && bid < b->buff_pool_cap && b->buff_pool[bid].shield_hits > 0) {
                has_shield = true;
                break;
            }
        }
    }
    if (has_shield) uf |= SH_UF_SHIELD;
    if (f & SH_FLAG_INVULNERABLE) uf |= SH_UF_INVULN;
    if (f & SH_FLAG_COLD)         uf |= SH_UF_COLD;
    if (f & SH_FLAG_SLEEP)        uf |= SH_UF_SLEEP;

    bool flying = false;
    if (u->side != SH_SIDE_ENEMY) {
        flying = (u->motion == SH_MOTION_FLY);
    } else if (f & SH_FLAG_LEVITATE) {
        flying = true;
    } else if (f & SH_FLAG_GROUNDBIND) {
        flying = false;
    } else {
        flying = (u->motion == SH_MOTION_FLY) || ((f & SH_FLAG_FLOAT) != 0u);
    }
    if (flying) uf |= SH_UF_FLYING;

    return uf;
}

uint32_t sh_wire_unit_anim(const ShBattle *b, const ShUnit *u) {
    if (!b || !u) return SH_ANIM_IDLE;
    if (!u->alive) return SH_ANIM_DIE;
    uint64_t f = u->has_stats ? u->s.flags : 0u;
    if (f & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP)) return SH_ANIM_STUN;
    if (u->side == SH_SIDE_ALLY && u->deployed_at > -1e300 && (b->time - u->deployed_at) < 0.35) {
        return SH_ANIM_DEPLOY;
    }
    if (unit_skill_active_ro(b, u)) return SH_ANIM_SKILL;
    if (u->swing_active || (u->last_attack_at > -1e300 && (b->time - u->last_attack_at) < 0.35)) {
        return SH_ANIM_ATTACK;
    }
    if (u->moving) return SH_ANIM_MOVE;
    return SH_ANIM_IDLE;
}

/* =========================================================================
 * C1. Direct Linear-Memory b.snap Encoder
 * ========================================================================= */

static const char *const SH_ELEM_NAMES[SH_ELEM_COUNT] = {
    "burn",
    "neural",
    "necrosis",
    "apoptosis",
    "erosion"
};

size_t sh_wire_emit_snap(const ShBattle *b, const char *field_id,
                         char *out, size_t cap) {
    ShBuf w;
    buf_init(&w, out, cap);
    if (!b) return buf_finish(&w);

    BUF_LIT(&w, "{\"t\":\"b.snap\",\"fieldId\":");
    buf_json_str(&w, field_id ? field_id : "");
    BUF_LIT(&w, ",\"gt\":");
    buf_r3(&w, b->time);
    BUF_LIT(&w, ",\"units\":[");

    const ShUnit *units = b->units;
    const int32_t n = b->unit_count;
    const double now = b->time;
    bool first_unit = true;
    bool any_elem = false;

    for (int32_t i = 0; i < n; i++) {
        const ShUnit *u = &units[i];
        bool visible = (u->deployed && u->alive && !u->hidden) ||
                       (!u->alive && u->death_at > -1e300 && (now - u->death_at) < 0.8);
        if (!visible) continue;

        if (!first_unit) buf_char(&w, ',');
        first_unit = false;

        double max_hp = 0.0;
        if (u->has_stats) {
            max_hp = u->s.max_hp;
        } else {
            const ShUnitBase *ub = sh_unit_base_ro(b, u);
            if (ub) max_hp = ub->max_hp;
        }
        int64_t mhp_i = round_i64_nonneg(max_hp);
        if (mhp_i < 1) mhp_i = 1;
        int64_t hp_i = 0;
        if (u->alive) {
            int64_t c_hp = (u->hp > 0.0 && isfinite(u->hp)) ? (int64_t)ceil(u->hp) : 1;
            if (c_hp < 1) c_hp = 1;
            if (c_hp > mhp_i) c_hp = mhp_i;
            hp_i = c_hp;
        }

        double sp = 0.0, sp_max = 0.0;
        if (u->ally_idx >= 0 && b->ally_ranges) {
            const ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
            sp_max = (sk->sp_cost > 0.0 && isfinite(sk->sp_cost)) ? sk->sp_cost : 0.0;
            if (sk->active && sp_max > 0.0) {
                if (sk->ammo_max > 0) {
                    double frac = (double)sk->ammo_left / (double)sk->ammo_max;
                    if (frac < 0.0) frac = 0.0;
                    if (frac > 1.0) frac = 1.0;
                    sp = sp_max * frac;
                } else if (sk->duration > 0.0) {
                    double frac = sk->active_left / sk->duration;
                    if (frac < 0.0) frac = 0.0;
                    if (frac > 1.0) frac = 1.0;
                    sp = sp_max * frac;
                } else {
                    sp = sp_max;
                }
            } else {
                sp = (sk->sp > 0.0 && isfinite(sk->sp)) ? sk->sp : 0.0;
                if (sp_max > 0.0 && sp > sp_max) sp = sp_max;
            }
        }

        uint32_t uf   = sh_wire_unit_flags(b, u);
        uint32_t anim = sh_wire_unit_anim(b, u);

        buf_char(&w, '[');
        buf_i64(&w, u->id);
        buf_char(&w, ',');
        buf_r2(&w, u->x);
        buf_char(&w, ',');
        buf_r2(&w, u->y);
        buf_char(&w, ',');
        buf_i64(&w, hp_i);
        buf_char(&w, ',');
        buf_i64(&w, mhp_i);
        buf_char(&w, ',');
        buf_r1(&w, sp);
        buf_char(&w, ',');
        buf_r1(&w, sp_max);
        buf_char(&w, ',');
        buf_u64(&w, uf);
        buf_char(&w, ',');
        buf_u64(&w, anim);
        buf_char(&w, ']');

        if (!any_elem && u->alive) {
            if (u->elem[0] > 0.0 || u->elem[1] > 0.0 || u->elem[2] > 0.0 ||
                u->elem[3] > 0.0 || u->elem[4] > 0.0) {
                any_elem = true;
            }
        }
    }

    int64_t p0_dp = (b->player_count > 0) ? floor_i64(b->players[0].dp) : 0;
    BUF_LIT(&w, "],\"dp\":");
    buf_i64(&w, p0_dp);
    BUF_LIT(&w, ",\"killed\":");
    buf_i64(&w, b->killed);
    BUF_LIT(&w, ",\"total\":");
    buf_i64(&w, b->total);
    BUF_LIT(&w, ",\"resolved\":");
    buf_i64(&w, (int64_t)b->killed + (int64_t)b->leaked_count);

    /* Optional: multi-player DP map */
    if (b->player_count > 1) {
        BUF_LIT(&w, ",\"dps\":{");
        for (int32_t p = 0; p < b->player_count; p++) {
            if (p > 0) buf_char(&w, ',');
            buf_char(&w, '"');
            buf_i64(&w, b->players[p].id);
            BUF_LIT(&w, "\":");
            buf_i64(&w, floor_i64(b->players[p].dp));
        }
        buf_char(&w, '}');
    }

    /* Optional: shared boss HP */
    if (b->cfg.has_shared_boss) {
        BUF_LIT(&w, ",\"boss\":{\"hp\":");
        buf_i64(&w, round_i64_nonneg(b->shared_boss_hp));
        BUF_LIT(&w, ",\"max\":");
        buf_i64(&w, round_i64_nonneg(b->shared_boss_max_hp));
        buf_char(&w, '}');
    }

    /* Optional: downed operators awaiting auto-redeploy */
    if (b->down_op_count > 0) {
        bool wrote_down = false;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t slot = b->ally_slots[i];
            if (slot < 0 || slot >= n) continue;
            const ShUnit *u = &units[slot];
            if (!u->has_body || u->alive || !(u->respawn_at < 1e300)) continue;
            if (!wrote_down) {
                BUF_LIT(&w, ",\"down\":[");
                wrote_down = true;
            } else {
                buf_char(&w, ',');
            }
            double dur = 0.0;
            if (u->death_at > -1e300 && u->respawn_at >= u->death_at) {
                dur = u->respawn_at - u->death_at;
            } else {
                const ShUnitBase *ub = sh_unit_base_ro(b, u);
                if (ub) dur = ub->respawn_time;
            }
            buf_char(&w, '[');
            buf_i64(&w, u->id);
            buf_char(&w, ',');
            buf_r2(&w, u->respawn_at);
            buf_char(&w, ',');
            buf_r2(&w, dur);
            BUF_LIT(&w, ",0,");
            buf_i64(&w, u->body_r >= 0 ? u->body_r : u->home_r);
            buf_char(&w, ',');
            buf_i64(&w, u->body_c >= 0 ? u->body_c : u->home_c);
            buf_char(&w, ']');
        }
        if (wrote_down) buf_char(&w, ']');
    }

    /* Optional: active elemental build-up gauges */
    if (any_elem) {
        BUF_LIT(&w, ",\"elem\":[");
        bool first_el = true;
        for (int32_t i = 0; i < n; i++) {
            const ShUnit *u = &units[i];
            if (!u->deployed || !u->alive || u->hidden) continue;
            if (!(u->elem[0] > 0.0 || u->elem[1] > 0.0 || u->elem[2] > 0.0 ||
                  u->elem[3] > 0.0 || u->elem[4] > 0.0)) {
                continue;
            }
            const ShUnitBase *ub = sh_unit_base_ro(b, u);
            double ecap = (u->kind == SH_KIND_ENEMY && (u->is_boss || (ub && ub->rank == SH_RANK_BOSS)))
                          ? SH_ELEMENT_GAUGE_MAX_LEADER : SH_ELEMENT_GAUGE_MAX;
            for (int32_t e = 0; e < SH_ELEM_COUNT; e++) {
                if (!(u->elem[e] > 0.0)) continue;
                double fill = u->elem[e] / ecap;
                if (fill > 1.0) fill = 1.0;
                if (!first_el) buf_char(&w, ',');
                first_el = false;
                buf_char(&w, '[');
                buf_i64(&w, u->id);
                buf_char(&w, ',');
                buf_json_str(&w, SH_ELEM_NAMES[e]);
                buf_char(&w, ',');
                buf_r2(&w, fill);
                BUF_LIT(&w, ",0,0]");
            }
        }
        buf_char(&w, ']');
    }

    buf_char(&w, '}');
    return buf_finish(&w);
}

/* =========================================================================
 * C2. Direct Linear-Memory b.sync Encoder
 * ========================================================================= */

size_t sh_wire_emit_sync(const ShBattle *b, const char *battle_id,
                         char *out, size_t cap) {
    ShBuf w;
    buf_init(&w, out, cap);
    if (!b) return buf_finish(&w);

    uint32_t h = sh_state_hash(b);
    BUF_LIT(&w, "{\"t\":\"b.sync\",\"battleId\":");
    buf_json_str(&w, battle_id ? battle_id : "");
    BUF_LIT(&w, ",\"tick\":");
    buf_i64(&w, b->tick_count);
    BUF_LIT(&w, ",\"h\":");
    buf_u64(&w, h);
    if (b->finished) {
        BUF_LIT(&w, ",\"done\":true");
    }
    buf_char(&w, '}');
    return buf_finish(&w);
}

/* =========================================================================
 * C3. Direct Linear-Memory m.damage Encoder (match damageBoard format)
 * ========================================================================= */

typedef struct OpDmgRow {
    int32_t  slot;
    int32_t  id;
    uint32_t uid;
    int32_t  def_id;
    double   dmg;
    double   heal;
    double   taken;
    int32_t  kills;
} OpDmgRow;

static void emit_owner_damage_row(ShBuf *w, const ShBattle *b, int32_t pi,
                                  const char *pid_str, const char *pname_str,
                                  int32_t seat_idx, const ShGameData *gd) {
    OpDmgRow ops[SH_MAX_ALLIES];
    int32_t op_count = 0;
    double other_dmg = 0.0;
    double other_heal = 0.0;
    double total_dmg = 0.0;
    double total_heal = 0.0;

    if (b && pi >= 0 && pi < b->player_count) {
        /* Pass 1: collect primary operators belonging to player pi */
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t slot = b->ally_slots[i];
            if (slot < 0 || slot >= b->unit_count) continue;
            const ShUnit *u = &b->units[slot];
            if (u->player_idx != pi) continue;
            if (u->kind == SH_KIND_OP && op_count < SH_MAX_ALLIES) {
                ops[op_count++] = (OpDmgRow){
                    .slot   = slot,
                    .id     = u->id,
                    .uid    = u->match_uid ? u->match_uid : (uint32_t)u->id,
                    .def_id = u->def_id,
                    .dmg    = u->stat_dmg,
                    .heal   = u->stat_heal,
                    .taken  = u->stat_taken,
                    .kills  = u->stat_kills
                };
            }
        }

        /* Pass 2: attribute tokens to their owner operator or to otherDamage/otherHealing */
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t slot = b->ally_slots[i];
            if (slot < 0 || slot >= b->unit_count) continue;
            const ShUnit *u = &b->units[slot];
            if (u->player_idx != pi || u->kind == SH_KIND_OP) continue;

            bool credited = false;
            if (u->kind == SH_KIND_TOKEN && u->owner_slot >= 0) {
                for (int32_t j = 0; j < op_count; j++) {
                    if (ops[j].slot == u->owner_slot) {
                        ops[j].dmg   += u->stat_dmg;
                        ops[j].heal  += u->stat_heal;
                        ops[j].kills += u->stat_kills;
                        credited = true;
                        break;
                    }
                }
            }
            if (!credited) {
                other_dmg  += u->stat_dmg;
                other_heal += u->stat_heal;
            }
        }
    }

    for (int32_t j = 0; j < op_count; j++) {
        total_dmg  += ops[j].dmg;
        total_heal += ops[j].heal;
    }
    total_dmg  += other_dmg;
    total_heal += other_heal;

    /* Insertion sort operators descending by damage, then healing, then id */
    for (int32_t j = 1; j < op_count; j++) {
        OpDmgRow key = ops[j];
        int32_t k = j - 1;
        while (k >= 0 &&
               (ops[k].dmg < key.dmg ||
                (ops[k].dmg == key.dmg && ops[k].heal < key.heal) ||
                (ops[k].dmg == key.dmg && ops[k].heal == key.heal && ops[k].id > key.id))) {
            ops[k + 1] = ops[k];
            k--;
        }
        ops[k + 1] = key;
    }

    char pid_fallback[32];
    const char *pid_use = pid_str;
    if (!pid_use || !pid_use[0]) {
        ShBuf pb;
        buf_init(&pb, pid_fallback, sizeof(pid_fallback));
        if (b && pi >= 0 && pi < b->player_count) {
            buf_i64(&pb, b->players[pi].id);
        } else {
            buf_i64(&pb, seat_idx >= 0 ? seat_idx : 0);
        }
        buf_finish(&pb);
        pid_use = pid_fallback;
    }

    BUF_LIT(w, "{\"playerId\":");
    buf_json_str(w, pid_use);
    if (pname_str && pname_str[0]) {
        BUF_LIT(w, ",\"name\":");
        buf_json_str(w, pname_str);
    }
    if (seat_idx >= 0) {
        BUF_LIT(w, ",\"seat\":");
        buf_i64(w, seat_idx);
    }
    BUF_LIT(w, ",\"total\":");
    buf_i64(w, round_i64_nonneg(total_dmg));
    BUF_LIT(w, ",\"healing\":");
    buf_i64(w, round_i64_nonneg(total_heal));
    BUF_LIT(w, ",\"seconds\":");
    buf_r3(w, b ? b->time : 0.0);
    BUF_LIT(w, ",\"operators\":[");

    for (int32_t j = 0; j < op_count; j++) {
        if (j > 0) buf_char(w, ',');
        const ShUnitDefEntry *def = gd ? sh_gd_get_unit(gd, ops[j].def_id) : NULL;
        char op_key[96];
        ShBuf kb;
        buf_init(&kb, op_key, sizeof(op_key));
        BUF_LIT(&kb, "[\"");
        for (const char *p = pid_use; *p; p++) {
            if (*p != '"' && *p != '\\') buf_char(&kb, *p);
        }
        BUF_LIT(&kb, "\",\"unit:");
        buf_i64(&kb, ops[j].id);
        BUF_LIT(&kb, "\"]");
        buf_finish(&kb);

        BUF_LIT(w, "{\"key\":");
        buf_json_str(w, op_key);
        BUF_LIT(w, ",\"uid\":");
        buf_u64(w, ops[j].uid);
        BUF_LIT(w, ",\"id\":");
        buf_i64(w, ops[j].id);
        BUF_LIT(w, ",\"defId\":");
        if (def && def->id_str[0]) {
            buf_json_str(w, def->id_str);
        } else {
            buf_char(w, '"');
            buf_i64(w, ops[j].def_id);
            buf_char(w, '"');
        }
        BUF_LIT(w, ",\"opId\":");
        if (def && def->id_str[0]) {
            buf_json_str(w, def->id_str);
        } else {
            buf_char(w, '"');
            buf_i64(w, ops[j].def_id);
            buf_char(w, '"');
        }
        BUF_LIT(w, ",\"damage\":");
        buf_i64(w, round_i64_nonneg(ops[j].dmg));
        BUF_LIT(w, ",\"healing\":");
        buf_i64(w, round_i64_nonneg(ops[j].heal));
        BUF_LIT(w, ",\"kills\":");
        buf_i64(w, ops[j].kills);
        BUF_LIT(w, ",\"taken\":");
        buf_i64(w, round_i64_nonneg(ops[j].taken));
        buf_char(w, '}');
    }

    BUF_LIT(w, "],\"otherDamage\":");
    buf_i64(w, round_i64_nonneg(other_dmg));
    BUF_LIT(w, ",\"otherHealing\":");
    buf_i64(w, round_i64_nonneg(other_heal));
    buf_char(w, '}');
}

size_t sh_wire_emit_match_damage(const ShBattle *b, const char *match_id,
                                 const char *phase, int32_t round_num,
                                 bool frozen,
                                 const char *const *player_ids,
                                 const char *const *player_names,
                                 const int32_t *player_seats,
                                 int32_t player_str_count,
                                 const ShGameData *gd,
                                 char *out, size_t cap) {
    ShBuf w;
    buf_init(&w, out, cap);
    if (!b) return buf_finish(&w);

    BUF_LIT(&w, "{\"t\":\"m.damage\",\"matchId\":");
    buf_json_str(&w, match_id ? match_id : "");
    BUF_LIT(&w, ",\"round\":");
    buf_i64(&w, round_num > 0 ? round_num : 1);
    BUF_LIT(&w, ",\"phase\":");
    buf_json_str(&w, phase ? phase : "normal");
    BUF_LIT(&w, ",\"status\":");
    buf_json_str(&w, frozen ? "frozen" : "live");
    BUF_LIT(&w, ",\"available\":true,\"owners\":[");

    for (int32_t pi = 0; pi < b->player_count; pi++) {
        if (pi > 0) buf_char(&w, ',');
        const char *pid_s = (player_ids && pi < player_str_count) ? player_ids[pi] : NULL;
        const char *pname_s = (player_names && pi < player_str_count) ? player_names[pi] : NULL;
        int32_t seat_i = (player_seats && pi < player_str_count) ? player_seats[pi] : pi;
        emit_owner_damage_row(&w, b, pi, pid_s, pname_s, seat_i, gd);
    }

    BUF_LIT(&w, "]}");
    return buf_finish(&w);
}

size_t sh_wire_emit_match_damage_multi_ex(const ShBattle *const *battles,
                                          const int32_t *player_idxs,
                                          int32_t seat_count,
                                          const char *match_id,
                                          const char *phase, int32_t round_num,
                                          bool frozen,
                                          const char *const *player_ids,
                                          const char *const *player_names,
                                          const ShGameData *gd,
                                          char *out, size_t cap) {
    ShBuf w;
    buf_init(&w, out, cap);
    if (!battles || seat_count <= 0) return buf_finish(&w);

    BUF_LIT(&w, "{\"t\":\"m.damage\",\"matchId\":");
    buf_json_str(&w, match_id ? match_id : "");
    BUF_LIT(&w, ",\"round\":");
    buf_i64(&w, round_num > 0 ? round_num : 1);
    BUF_LIT(&w, ",\"phase\":");
    buf_json_str(&w, phase ? phase : "normal");
    BUF_LIT(&w, ",\"status\":");
    buf_json_str(&w, frozen ? "frozen" : "live");
    BUF_LIT(&w, ",\"available\":true,\"owners\":[");

    bool first = true;
    for (int32_t s = 0; s < seat_count; s++) {
        const ShBattle *b = battles[s];
        if (!b) continue;
        int32_t pi = player_idxs ? player_idxs[s] : 0;
        if (pi < 0 || pi >= b->player_count) continue;
        if (!first) buf_char(&w, ',');
        first = false;
        const char *pid_s = player_ids ? player_ids[s] : NULL;
        const char *pname_s = player_names ? player_names[s] : NULL;
        emit_owner_damage_row(&w, b, pi, pid_s, pname_s, s, gd);
    }

    BUF_LIT(&w, "]}");
    return buf_finish(&w);
}

size_t sh_wire_emit_match_damage_multi(const ShBattle *const *battles,
                                       int32_t seat_count,
                                       const char *match_id,
                                       const char *phase, int32_t round_num,
                                       bool frozen,
                                       const char *const *player_ids,
                                       const char *const *player_names,
                                       const ShGameData *gd,
                                       char *out, size_t cap) {
    return sh_wire_emit_match_damage_multi_ex(battles, NULL, seat_count, match_id,
                                              phase, round_num, frozen,
                                              player_ids, player_names, gd, out, cap);
}

size_t sh_wire_emit_damage(const ShBattle *b, const char *field_id,
                           const char *kind, int32_t round_num,
                           const ShGameData *gd,
                           char *out, size_t cap) {
    return sh_wire_emit_match_damage(b, field_id, kind, round_num,
                                     b ? b->finished : false,
                                     NULL, NULL, NULL, 0, gd, out, cap);
}

/* =========================================================================
 * C4. Combat Event Ring Buffer & b.ev Encoder
 * ========================================================================= */

void sh_ev_ring_init(ShEventRing *ring) {
    if (!ring) return;
    ring->head = 0u;
    ring->count = 0u;
    ring->dropped = 0u;
}

void sh_ev_ring_clear(ShEventRing *ring) {
    if (!ring) return;
    ring->head = 0u;
    ring->count = 0u;
}

void sh_ev_ring_push(ShEventRing *ring, const ShEvent *ev) {
    if (!ring || !ev) return;
    if (ring->count >= SH_EVENT_RING_CAP) {
        /* Drop oldest half on overflow (exact match to EVENT_BUFFER_CAP) */
        const uint32_t drop = SH_EVENT_RING_CAP / 2u;
        ring->head = (ring->head + drop) & (SH_EVENT_RING_CAP - 1u);
        ring->count -= drop;
        ring->dropped += drop;
    }
    uint32_t idx = (ring->head + ring->count) & (SH_EVENT_RING_CAP - 1u);
    ring->items[idx] = *ev;
    ring->count++;
}

static const char *atk_vis_str(uint8_t vis) {
    switch ((ShAtkVisKind)vis) {
        case SH_ATK_VIS_ARROW:      return "arrow";
        case SH_ATK_VIS_ORB:        return "orb";
        case SH_ATK_VIS_BOLT:       return "bolt";
        case SH_ATK_VIS_ENEMY:      return "enemy";
        case SH_ATK_VIS_BEAM:       return "beam";
        case SH_ATK_VIS_BOMB:       return "bomb";
        case SH_ATK_VIS_LOB:        return "lob";
        case SH_ATK_VIS_DRONE:      return "drone";
        case SH_ATK_VIS_BOOMERANG:  return "boomerang";
        case SH_ATK_VIS_DRONE_BOMB: return "droneBomb";
        case SH_ATK_VIS_CHAIN:      return "chain";
        case SH_ATK_VIS_CHAIN_HEAL: return "chainHeal";
        case SH_ATK_VIS_NONE:
        default:                    return "none";
    }
}

static const char *dmg_type_wire_str(uint8_t dt) {
    switch ((ShDmgType)dt) {
        case SH_DMG_PHYS: return "phys";
        case SH_DMG_ARTS: return "arts";
        case SH_DMG_TRUE: return "true";
        case SH_DMG_HEAL: return "heal";
        default:          return "phys";
    }
}

static const char *status_wire_str(uint8_t st) {
    switch ((ShStatusId)st) {
        case SH_STATUS_STUN:       return "stun";
        case SH_STATUS_COLD:       return "cold";
        case SH_STATUS_FREEZE:     return "freeze";
        case SH_STATUS_BIND:       return "bind";
        case SH_STATUS_SLOW:       return "slow";
        case SH_STATUS_SLEEP:      return "sleep";
        case SH_STATUS_SILENCE:    return "silence";
        case SH_STATUS_FEAR:       return "fear";
        case SH_STATUS_LEVITATE:   return "levitate";
        case SH_STATUS_TAUNT:      return "taunt";
        case SH_STATUS_CAMOU:        return "camouflage";
        case SH_STATUS_STEALTH:      return "invisible";
        case SH_STATUS_INVULNERABLE: return "invuln";
        case SH_STATUS_SLUGGISH:     return "slow";
        case SH_STATUS_TREMBLE:      return "tremble";
        case SH_STATUS_DISARM:       return "disarm";
        case SH_STATUS_PALSY:        return "palsy";
        case SH_STATUS_FRAGILE:      return "fragile";
        case SH_STATUS_WEAKEN:       return "weaken";
        default:                   return "status";
    }
}

size_t sh_wire_emit_events(ShEventRing *ring, const char *field_id,
                           double gt, char *out, size_t cap) {
    if (!ring || ring->count == 0u) {
        if (out && cap > 0) out[0] = '\0';
        return 0u;
    }

    ShBuf w;
    buf_init(&w, out, cap);

    BUF_LIT(&w, "{\"t\":\"b.ev\",\"fieldId\":");
    buf_json_str(&w, field_id ? field_id : "");
    BUF_LIT(&w, ",\"gt\":");
    buf_r3(&w, gt);
    BUF_LIT(&w, ",\"ev\":[");

    for (uint32_t i = 0; i < ring->count; i++) {
        if (i > 0u) buf_char(&w, ',');
        const ShEvent *e = &ring->items[(ring->head + i) & (SH_EVENT_RING_CAP - 1u)];
        switch ((ShEventType)e->type) {
            case SH_EV_SPAWN:
                BUF_LIT(&w, "[\"spawn\",{\"id\":");
                buf_i64(&w, e->src_id);
                BUF_LIT(&w, ",\"def\":");
                buf_i64(&w, e->arg_i);
                BUF_LIT(&w, ",\"x\":");
                buf_r2(&w, e->x);
                BUF_LIT(&w, ",\"y\":");
                buf_r2(&w, e->y);
                BUF_LIT(&w, "}]");
                break;
            case SH_EV_DEPLOY:
                BUF_LIT(&w, "[\"deploy\",");
                buf_i64(&w, e->src_id);
                buf_char(&w, ']');
                break;
            case SH_EV_DIE:
                BUF_LIT(&w, "[\"die\",");
                buf_i64(&w, e->src_id);
                BUF_LIT(&w, ",\"kill\"]");
                break;
            case SH_EV_LEAK:
                BUF_LIT(&w, "[\"leak\",");
                buf_i64(&w, e->src_id);
                buf_char(&w, ']');
                break;
            case SH_EV_ATK:
                BUF_LIT(&w, "[\"atk\",");
                buf_i64(&w, e->src_id);
                buf_char(&w, ',');
                buf_i64(&w, e->dst_id);
                buf_char(&w, ',');
                buf_json_str(&w, atk_vis_str(e->subtype));
                buf_char(&w, ']');
                break;
            case SH_EV_DMG:
                BUF_LIT(&w, "[\"dmg\",");
                buf_i64(&w, e->dst_id);
                buf_char(&w, ',');
                buf_i64(&w, round_i64_nonneg(e->val));
                buf_char(&w, ',');
                buf_json_str(&w, dmg_type_wire_str(e->subtype));
                buf_char(&w, ']');
                break;
            case SH_EV_HEAL:
                BUF_LIT(&w, "[\"heal\",");
                buf_i64(&w, e->dst_id);
                buf_char(&w, ',');
                buf_i64(&w, round_i64_nonneg(e->val));
                buf_char(&w, ']');
                break;
            case SH_EV_SKILL:
                BUF_LIT(&w, "[\"skill\",");
                buf_i64(&w, e->src_id);
                if (e->flags) { BUF_LIT(&w, ",1]"); }
                else          { BUF_LIT(&w, ",0]"); }
                break;
            case SH_EV_ENGAGE:
                BUF_LIT(&w, "[\"engage\",");
                buf_i64(&w, e->src_id);
                buf_char(&w, ']');
                break;
            case SH_EV_RATE:
                BUF_LIT(&w, "[\"rate\",");
                buf_i64(&w, e->src_id);
                buf_char(&w, ',');
                buf_r3(&w, e->val);
                buf_char(&w, ']');
                break;
            case SH_EV_STATUS:
                BUF_LIT(&w, "[\"status\",");
                buf_i64(&w, e->dst_id);
                buf_char(&w, ',');
                buf_json_str(&w, status_wire_str(e->subtype));
                if (e->val > 0.0 || e->flags) { BUF_LIT(&w, ",1]"); }
                else                          { BUF_LIT(&w, ",0]"); }
                break;
            case SH_EV_FX:
            default:
                BUF_LIT(&w, "[\"fx\",\"fx\",");
                buf_r2(&w, e->x);
                buf_char(&w, ',');
                buf_r2(&w, e->y);
                BUF_LIT(&w, ",{}]");
                break;
        }
    }

    BUF_LIT(&w, "]}");
    size_t len = buf_finish(&w);

    /* Drain only when caller provided a sufficiently large buffer */
    if (out && len < cap) {
        sh_ev_ring_clear(ring);
    }
    return len;
}

/* =========================================================================
 * D. Cadence, Coalescing & Shared-Boss b.ext Tracker
 * ========================================================================= */

int32_t sh_wire_snapshot_every(double speed, double hz) {
    if (!isfinite(speed) || speed <= 0.0) speed = 1.0;
    if (!isfinite(hz) || hz <= 0.0) hz = 10.0;
    double raw = speed / (SH_TICK * hz * 3.0);
    int32_t mult = (int32_t)ceil(raw - 1e-12);
    int32_t every = mult * 3;
    return every < 3 ? 3 : every;
}

void sh_wire_tracker_init(ShWireTracker *tr, double speed, double snap_hz, int64_t now_ms) {
    if (!tr) return;
    memset(tr, 0, sizeof(*tr));
    tr->speed = (isfinite(speed) && speed > 0.0) ? speed : 1.0;
    tr->snap_hz = (isfinite(snap_hz) && snap_hz > 0.0) ? snap_hz : 10.0;
    tr->snapshot_every = sh_wire_snapshot_every(tr->speed, tr->snap_hz);
    tr->last_snap_tick = -1;
    tr->last_sync_tick = -1;
    tr->damage_interval_ms = SH_WIRE_DAMAGE_MS;
    tr->damage_at_ms = now_ms + tr->damage_interval_ms;
    tr->last_boss_hp = -1;
    tr->boss_log_count = 0;
}

void sh_wire_tracker_set_speed(ShWireTracker *tr, double speed, double snap_hz) {
    if (!tr) return;
    if (isfinite(speed) && speed > 0.0) tr->speed = speed;
    if (isfinite(snap_hz) && snap_hz > 0.0) tr->snap_hz = snap_hz;
    tr->snapshot_every = sh_wire_snapshot_every(tr->speed, tr->snap_hz);
}

bool sh_wire_tracker_should_snap(const ShWireTracker *tr, const ShBattle *b) {
    if (!tr || !b) return false;
    if (tr->last_snap_tick == b->tick_count) return false;
    if (b->finished) return true;
    if (b->tick_count == 0) return tr->last_snap_tick < 0;
    int32_t every = tr->snapshot_every >= 3 ? tr->snapshot_every : 3;
    return (b->tick_count % every) == 0;
}

void sh_wire_tracker_mark_snap(ShWireTracker *tr, const ShBattle *b) {
    if (!tr || !b) return;
    tr->last_snap_tick = b->tick_count;
}

bool sh_wire_tracker_is_sync(const ShWireTracker *tr, const ShBattle *b) {
    if (!tr || !b) return false;
    if (tr->last_sync_tick == b->tick_count) return false;
    return sh_is_sync_tick(b);
}

void sh_wire_tracker_mark_sync(ShWireTracker *tr, const ShBattle *b) {
    if (!tr || !b) return;
    tr->last_sync_tick = b->tick_count;
}

bool sh_wire_tracker_poll_damage(ShWireTracker *tr, int64_t now_ms) {
    if (!tr) return false;
    if (now_ms < tr->damage_at_ms) return false;
    int64_t iv = tr->damage_interval_ms > 0 ? tr->damage_interval_ms : SH_WIRE_DAMAGE_MS;
    tr->damage_at_ms = now_ms + iv;
    return true;
}

bool sh_wire_tracker_record_boss(ShWireTracker *tr, const ShBattle *b) {
    if (!tr || !b || !b->cfg.has_shared_boss) return false;
    int64_t hp = round_i64_nonneg(b->shared_boss_hp);
    if (hp == tr->last_boss_hp) return false;
    tr->last_boss_hp = hp;

    /* Coalesce updates occurring on the same tick */
    if (tr->boss_log_count > 0 && tr->boss_log[tr->boss_log_count - 1].tick == b->tick_count) {
        tr->boss_log[tr->boss_log_count - 1].hp = hp;
        return true;
    }
    if (tr->boss_log_count < SH_BOSS_LOG_CAP) {
        tr->boss_log[tr->boss_log_count++] = (ShBossHpEntry){ .tick = b->tick_count, .hp = hp };
    } else {
        tr->boss_log[SH_BOSS_LOG_CAP - 1] = (ShBossHpEntry){ .tick = b->tick_count, .hp = hp };
    }
    return true;
}

size_t sh_wire_emit_ext(ShWireTracker *tr, const char *battle_id,
                        char *out, size_t cap) {
    if (!tr || tr->boss_log_count <= 0) {
        if (out && cap > 0) out[0] = '\0';
        return 0u;
    }

    ShBuf w;
    buf_init(&w, out, cap);

    BUF_LIT(&w, "{\"t\":\"b.ext\",\"battleId\":");
    buf_json_str(&w, battle_id ? battle_id : "");
    BUF_LIT(&w, ",\"bossHp\":[");
    for (int32_t i = 0; i < tr->boss_log_count; i++) {
        if (i > 0) buf_char(&w, ',');
        buf_char(&w, '[');
        buf_i64(&w, tr->boss_log[i].tick);
        buf_char(&w, ',');
        buf_i64(&w, tr->boss_log[i].hp);
        buf_char(&w, ']');
    }
    BUF_LIT(&w, "]}");
    size_t len = buf_finish(&w);

    if (out && len < cap) {
        tr->boss_log_count = 0;
    }
    return len;
}
