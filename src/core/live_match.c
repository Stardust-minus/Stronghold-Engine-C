/* src/core/live_match.c — Pure C23 Zero-Node Live Match Runtime & Native AI Bot
 *                         Turn Planner */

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

#include "stronghold/sh_enemies_full.h"
#include "stronghold/sh_combat_systems_full.h"
#include "stronghold/sh_kits_shared.h"

#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Process-shared read-only 277-operator kit registry (initialized once, zero leak) */
static ShOpKitRegistry g_live_opkit_reg;
static pthread_once_t  g_live_opkit_once = PTHREAD_ONCE_INIT;

static void init_default_opkit_registry(void) {
    sh_opkit_registry_init(&g_live_opkit_reg);
    sh_opkits_register_all(&g_live_opkit_reg);
}

static const ShOpKitRegistry *get_default_opkit_registry(void) {
    pthread_once(&g_live_opkit_once, init_default_opkit_registry);
    return &g_live_opkit_reg;
}

/* =========================================================================
 * Constants & Defaults
 * ========================================================================= */

#define SH_LIVE_DEFAULT_MAX_ROUNDS       5
#define SH_LIVE_DEFAULT_NUM_BANDS        4
#define SH_LIVE_DEFAULT_NUM_SPS          4
#define SH_LIVE_DEFAULT_SNAP_HZ          10.0
#define SH_LIVE_DEFAULT_BATTLE_LIMIT_S   90.0
#define SH_LIVE_DEFAULT_MAX_TICKS_STEP   300
#define SH_LIVE_DEFAULT_INFO_CHECK_MS    25000
#define SH_LIVE_DEFAULT_BAND_DRAFT_MS    50000
#define SH_LIVE_DEFAULT_SP_DRAFT_MS      30000
#define SH_LIVE_DEFAULT_PREP_MS          45000
#define SH_LIVE_DEFAULT_COMBAT_LIMIT_MS  180000
#define SH_LIVE_DEFAULT_RESULT_MS        5000
#define SH_LIVE_EMIT_INIT_CAP            16384u
#define SH_EQUIP_UID_BASE                UINT32_C(1000000)

static const char *const SH_DEFAULT_STAGE_ROWS[SH_ROWS] = {
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXErrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX"
};

static const int32_t SH_DEFAULT_MELEE_RANGE[4] = { 0, 0, 0, 1 };
static const int32_t SH_DEFAULT_RANGED_RANGE[16] = {
    0, 0, 0, 1, 0, 2, 0, 3, -1, 1, 1, 1, -1, 2, 1, 2
};

/* =========================================================================
 * Phase Name Helper
 * ========================================================================= */

const char *sh_phase_name(ShMatchPhase phase) {
    switch (phase) {
        case SH_PHASE_INFO_CHECK:    return "INFO_CHECK";
        case SH_PHASE_BAND_DRAFT:    return "BAND_DRAFT";
        case SH_PHASE_CUSTOM_CHECK:  return "CUSTOM_CHECK";
        case SH_PHASE_SP_DRAFT:      return "SP_DRAFT";
        case SH_PHASE_ROUND_START:   return "ROUND_START";
        case SH_PHASE_PREP:          return "PREP";
        case SH_PHASE_COMBAT:        return "COMBAT";
        case SH_PHASE_UNITE:         return "UNITE";
        case SH_PHASE_FINAL_ASSAULT: return "FINAL_ASSAULT";
        case SH_PHASE_HIDDEN_CORE:   return "HIDDEN_CORE";
        case SH_PHASE_SETTLE:        return "SETTLE";
        case SH_PHASE_RESULT:        return "RESULT";
        case SH_PHASE_ENDED:         return "ENDED";
        default:                     return "ENDED";
    }
}

/* =========================================================================
 * Overflow-Safe Zero-Alloc JSON Writer
 * ========================================================================= */

typedef struct ShJsonBuf {
    char  *out;
    size_t cap;
    size_t pos;
} ShJsonBuf;

static const char SH_J_DIGITS2[200] =
    "0001020304050607080910111213141516171819"
    "2021222324252627282930313233343536373839"
    "4041424344454647484950515253545556575859"
    "6061626364656667686970717273747576777879"
    "8081828384858687888990919293949596979899";

static inline void jbuf_init(ShJsonBuf *b, char *out, size_t cap) {
    b->out = out;
    b->cap = cap;
    b->pos = 0u;
}

static inline size_t jbuf_finish(ShJsonBuf *b) {
    if (b->out && b->cap > 0u) {
        b->out[b->pos < b->cap ? b->pos : (b->cap - 1u)] = '\0';
    }
    return b->pos;
}

static inline void jbuf_char(ShJsonBuf *b, char c) {
    if (b->out && b->pos + 1u < b->cap) {
        b->out[b->pos] = c;
    }
    b->pos++;
}

static inline void jbuf_raw(ShJsonBuf *b, const char *s, size_t n) {
    if (b->out && b->pos + 1u < b->cap) {
        size_t avail = (b->cap - 1u) - b->pos;
        size_t copy = n < avail ? n : avail;
        memcpy(b->out + b->pos, s, copy);
    }
    b->pos += n;
}

#define JBUF_LIT(b, lit) jbuf_raw((b), (lit), sizeof(lit) - 1u)

static void jbuf_str(ShJsonBuf *b, const char *s) {
    if (!s) {
        JBUF_LIT(b, "\"\"");
        return;
    }
    jbuf_char(b, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c == '"') { JBUF_LIT(b, "\\\""); }
        else if (c == '\\') { JBUF_LIT(b, "\\\\"); }
        else if (c == '\n') { JBUF_LIT(b, "\\n"); }
        else if (c == '\r') { JBUF_LIT(b, "\\r"); }
        else if (c == '\t') { JBUF_LIT(b, "\\t"); }
        else if (c < 0x20u) { continue; }
        else { jbuf_char(b, (char)c); }
    }
    jbuf_char(b, '"');
}

static inline void jbuf_u64(ShJsonBuf *b, uint64_t v) {
    char tmp[24];
    char *p = tmp + sizeof(tmp);
    while (v >= 100u) {
        uint32_t rem = (uint32_t)(v % 100u);
        v /= 100u;
        p -= 2;
        p[0] = SH_J_DIGITS2[rem * 2u];
        p[1] = SH_J_DIGITS2[rem * 2u + 1u];
    }
    if (v >= 10u) {
        p -= 2;
        p[0] = SH_J_DIGITS2[v * 2u];
        p[1] = SH_J_DIGITS2[v * 2u + 1u];
    } else {
        *--p = (char)('0' + v);
    }
    jbuf_raw(b, p, (size_t)((tmp + sizeof(tmp)) - p));
}

static inline void jbuf_i64(ShJsonBuf *b, int64_t v) {
    if (v < 0) {
        jbuf_char(b, '-');
        uint64_t u = (uint64_t)(-(v + 1)) + 1u;
        jbuf_u64(b, u);
    } else {
        jbuf_u64(b, (uint64_t)v);
    }
}

static inline void jbuf_bool(ShJsonBuf *b, bool v) {
    if (v) JBUF_LIT(b, "true");
    else   JBUF_LIT(b, "false");
}

static inline int64_t lm_round_i64(double x) {
    if (!isfinite(x)) return 0;
    if (x > 1e15) return (int64_t)1e15;
    if (x < -1e15) return -(int64_t)1e15;
    return (int64_t)floor(x + 0.5);
}

static void jbuf_f3(ShJsonBuf *b, double v) {
    if (!isfinite(v)) {
        jbuf_char(b, '0');
        return;
    }
    int64_t scaled = lm_round_i64(v * 1000.0);
    if (scaled == 0) {
        jbuf_char(b, '0');
        return;
    }
    if (scaled < 0) {
        jbuf_char(b, '-');
        scaled = -scaled;
    }
    uint64_t whole = (uint64_t)(scaled / 1000);
    uint32_t frac = (uint32_t)(scaled % 1000);
    jbuf_u64(b, whole);
    if (frac > 0u) {
        jbuf_char(b, '.');
        char fbuf[3];
        fbuf[0] = (char)('0' + (frac / 100u));
        fbuf[1] = (char)('0' + ((frac / 10u) % 10u));
        fbuf[2] = (char)('0' + (frac % 10u));
        size_t flen = 3u;
        while (flen > 1u && fbuf[flen - 1u] == '0') flen--;
        jbuf_raw(b, fbuf, flen);
    }
}

static void copy_str_bounded(char *dst, size_t dst_cap, const char *src) {
    if (!dst || dst_cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_cap) n = dst_cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static const char *dir_name(uint8_t dir) {
    switch (dir) {
        case SH_DIR_UP:    return "UP";
        case SH_DIR_RIGHT: return "RIGHT";
        case SH_DIR_DOWN:  return "DOWN";
        case SH_DIR_LEFT:  return "LEFT";
        default:           return "RIGHT";
    }
}

static void format_match_id_str(char out[32], uint32_t match_id) {
    ShJsonBuf jb;
    jbuf_init(&jb, out, 32u);
    JBUF_LIT(&jb, "m_");
    jbuf_u64(&jb, match_id);
    jbuf_finish(&jb);
}

static ShBattle *lm_battle_of_seat(const ShLiveMatch *lm, int32_t seat) {
    if (!lm || seat < 0 || seat >= lm->match.num_players) return NULL;
    if (lm->phase == SH_PHASE_UNITE && lm->unite_battle) return lm->unite_battle;
    if (lm->battles[seat]) return lm->battles[seat];
    int32_t partner = lm->seat_boss_partner[seat];
    if (partner >= 0 && partner < lm->match.num_players && lm->battles[partner]) {
        return lm->battles[partner];
    }
    return NULL;
}

static void format_seat_field_id(char out[64], const ShLiveMatch *lm, int32_t seat) {
    ShJsonBuf jb;
    jbuf_init(&jb, out, 64u);
    if (lm && lm->phase == SH_PHASE_UNITE) {
        JBUF_LIT(&jb, "u");
    } else if (lm && (lm->phase == SH_PHASE_FINAL_ASSAULT || lm->phase == SH_PHASE_HIDDEN_CORE) &&
               seat >= 0 && seat < lm->match.num_players && lm->seat_boss_pair_idx[seat] >= 0) {
        jbuf_char(&jb, 'b');
        jbuf_i64(&jb, lm->seat_boss_pair_idx[seat] + 1);
    } else if (lm && seat >= 0 && seat < lm->match.num_players && lm->player_ids[seat][0] != '\0') {
        JBUF_LIT(&jb, "n:");
        jbuf_raw(&jb, lm->player_ids[seat], strlen(lm->player_ids[seat]));
    } else {
        jbuf_char(&jb, 'f');
        jbuf_i64(&jb, seat);
    }
    jbuf_finish(&jb);
}

static void format_battle_id_str(char out[64], const ShLiveMatch *lm, int32_t seat) {
    ShJsonBuf jb;
    jbuf_init(&jb, out, 64u);
    JBUF_LIT(&jb, "m_");
    jbuf_u64(&jb, lm->match.match_id);
    jbuf_char(&jb, '.');
    jbuf_i64(&jb, lm->round);
    jbuf_char(&jb, '.');
    jbuf_u64(&jb, lm->battle_seq > 0u ? lm->battle_seq : 1u);
    JBUF_LIT(&jb, ".f");
    jbuf_i64(&jb, seat);
    jbuf_finish(&jb);
}

/* =========================================================================
 * Error Mapping & Internal Helpers
 * ========================================================================= */

static inline ShLiveErr map_match_err(ShMatchErr err) {
    return (ShLiveErr)err;
}

static bool ensure_emit_buf(ShLiveMatch *lm, size_t need) {
    if (!lm) return false;
    if (lm->emit_buf && lm->emit_buf_cap >= need) return true;
    size_t ncap = lm->emit_buf_cap ? lm->emit_buf_cap : SH_LIVE_EMIT_INIT_CAP;
    while (ncap < need) {
        if (ncap > (SIZE_MAX / 2u)) return false;
        ncap *= 2u;
    }
    char *nb = (char *)realloc(lm->emit_buf, ncap);
    if (!nb) return false;
    lm->emit_buf = nb;
    lm->emit_buf_cap = ncap;
    return true;
}

static inline bool seat_valid(const ShLiveMatch *lm, int32_t seat) {
    return lm && seat >= 0 && seat < lm->match.num_players;
}

static inline bool seat_alive(const ShLiveMatch *lm, int32_t seat) {
    if (!seat_valid(lm, seat)) return false;
    return !lm->match.players[seat].eliminated && !lm->seats[seat].left;
}

static inline void mark_dirty_all_priv(ShLiveMatch *lm) {
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        lm->dirty_private_mask |= (UINT32_C(1) << (uint32_t)s);
    }
}

static inline void mark_dirty_seat(ShLiveMatch *lm, int32_t seat, bool pub) {
    if (seat >= 0 && seat < SH_MAX_PLAYER_CAPACITY) {
        lm->dirty_private_mask |= (UINT32_C(1) << (uint32_t)seat);
        if (lm->phase == SH_PHASE_PREP) {
            for (int32_t w = 0; w < lm->match.num_players; w++) {
                if (w != seat && lm->seat_peek_open[w]) {
                    lm->seat_peek_pending_mask |= (UINT32_C(1) << (uint32_t)w);
                }
            }
            bool is_boss_r = (lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active;
            int32_t mate = lm->seat_boss_partner[seat];
            if (is_boss_r && mate >= 0 && mate < lm->match.num_players && mate != seat) {
                lm->dirty_private_mask |= (UINT32_C(1) << (uint32_t)mate);
            }
        }
    }
    if (pub) lm->dirty_public = true;
    lm->seq++;
}

static void lm_mark_pool_peers_dirty(ShLiveMatch *lm, int32_t acting_seat) {
    if (!lm) return;
    int32_t grp = acting_seat / 4;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (s == acting_seat) continue;
        if ((s / 4) != grp) continue;
        if (!seat_alive(lm, s) || lm->match.players[s].is_bot) continue;
        lm->dirty_private_mask |= (UINT32_C(1) << (uint32_t)s);
    }
}

static void lm_push_pending_msg(ShLiveMatch *lm, int32_t target_seat, const char *json) {
    if (!lm || !json || !json[0]) return;
    if (lm->pending_msg_count >= SH_PENDING_MSG_CAP) {
        memmove(&lm->pending_msgs[0], &lm->pending_msgs[1],
                (size_t)(SH_PENDING_MSG_CAP - 1) * sizeof(ShPendingMsg));
        lm->pending_msg_count = SH_PENDING_MSG_CAP - 1;
    }
    ShPendingMsg *pm = &lm->pending_msgs[lm->pending_msg_count++];
    pm->target_seat = target_seat;
    copy_str_bounded(pm->json, sizeof(pm->json), json);
}

static void lm_push_toast(ShLiveMatch *lm, int32_t target_seat, const char *kind, const char *text) {
    if (!lm || !text) return;
    char buf[640];
    ShJsonBuf jb;
    jbuf_init(&jb, buf, sizeof(buf));
    JBUF_LIT(&jb, "{\"t\":\"m.toast\",\"kind\":");
    jbuf_str(&jb, (kind && kind[0]) ? kind : "info");
    JBUF_LIT(&jb, ",\"text\":");
    jbuf_str(&jb, text);
    jbuf_char(&jb, '}');
    size_t n = jbuf_finish(&jb);
    if (n > 0u && n < sizeof(buf)) lm_push_pending_msg(lm, target_seat, buf);
}

static void lm_push_ticker(ShLiveMatch *lm, const char *type, int32_t priority,
                           const char *player_id, const char *text) {
    if (!lm || !text) return;
    char buf[640];
    ShJsonBuf jb;
    jbuf_init(&jb, buf, sizeof(buf));
    JBUF_LIT(&jb, "{\"t\":\"m.ticker\",\"id\":");
    jbuf_u64(&jb, ++lm->seq);
    JBUF_LIT(&jb, ",\"type\":");
    jbuf_str(&jb, (type && type[0]) ? type : "CUSTOM");
    JBUF_LIT(&jb, ",\"priority\":");
    jbuf_i64(&jb, priority);
    if (player_id && player_id[0]) {
        JBUF_LIT(&jb, ",\"playerId\":");
        jbuf_str(&jb, player_id);
    }
    JBUF_LIT(&jb, ",\"text\":");
    jbuf_str(&jb, text);
    jbuf_char(&jb, '}');
    size_t n = jbuf_finish(&jb);
    if (n > 0u && n < sizeof(buf)) lm_push_pending_msg(lm, SH_EMIT_ALL, buf);
}

static void lm_push_layer(ShLiveMatch *lm, int32_t seat, const char *bond_id, int32_t add) {
    if (!lm || !seat_valid(lm, seat) || !bond_id || !bond_id[0] || add <= 0) return;
    char buf[256];
    ShJsonBuf jb;
    jbuf_init(&jb, buf, sizeof(buf));
    JBUF_LIT(&jb, "{\"t\":\"m.layer\",\"playerId\":");
    jbuf_str(&jb, lm->player_ids[seat]);
    JBUF_LIT(&jb, ",\"bondId\":");
    jbuf_str(&jb, bond_id);
    JBUF_LIT(&jb, ",\"add\":");
    jbuf_i64(&jb, add);
    jbuf_char(&jb, '}');
    size_t n = jbuf_finish(&jb);
    if (n > 0u && n < sizeof(buf)) lm_push_pending_msg(lm, seat, buf);
}

/* Largest-remainder proportional sync of alive players' LP to lm->team_lp during Boss/Hidden Core */
static void lm_sync_team_lp(ShLiveMatch *lm) {
    if (!lm) return;
    int32_t alive_seats[SH_MAX_PLAYER_CAPACITY];
    int32_t na = 0;
    int32_t base_sum = 0;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        alive_seats[na++] = s;
        int32_t w = lm->seats[s].lp_at_final > 0 ? lm->seats[s].lp_at_final
                                                 : (lm->match.players[s].hp > 0 ? lm->match.players[s].hp : 1);
        base_sum += w;
    }
    if (na <= 0) return;
    int32_t target = lm->team_lp > 0 ? lm->team_lp : 0;
    if (target == 0) {
        for (int32_t i = 0; i < na; i++) lm->match.players[alive_seats[i]].hp = 0;
        return;
    }
    int32_t shares[SH_MAX_PLAYER_CAPACITY];
    double rems[SH_MAX_PLAYER_CAPACITY];
    int32_t assigned = 0;
    for (int32_t i = 0; i < na; i++) {
        int32_t s = alive_seats[i];
        int32_t w = lm->seats[s].lp_at_final > 0 ? lm->seats[s].lp_at_final : 1;
        double exact = (base_sum > 0) ? ((double)target * (double)w / (double)base_sum)
                                      : ((double)target / (double)na);
        shares[i] = (int32_t)floor(exact);
        rems[i] = exact - (double)shares[i];
        assigned += shares[i];
    }
    int32_t rem_cnt = target - assigned;
    for (int32_t k = 0; k < rem_cnt; k++) {
        int32_t best = 0;
        for (int32_t i = 1; i < na; i++) {
            if (rems[i] > rems[best]) best = i;
        }
        shares[best]++;
        rems[best] = -1.0;
    }
    for (int32_t i = 0; i < na; i++) {
        lm->match.players[alive_seats[i]].hp = shares[i];
    }
}

static int32_t count_board_units_p(const ShMatchPlayer *p) {
    int32_t n = 0;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (p->board[i].active) n++;
    }
    return n;
}

static const ShGrid *get_active_grid(ShLiveMatch *lm) {
    if (lm->shared_grid) return lm->shared_grid;
    if (!lm->owned_default_grid) {
        ShGrid *g = (ShGrid *)malloc(sizeof(ShGrid));
        if (!g) return NULL;
        ShRect rect = { 0, SH_ROWS - 1, 0, SH_COLS - 1 };
        sh_grid_init(g, rect);
        sh_grid_load_default_rows(g, SH_DEFAULT_STAGE_ROWS, SH_ROWS);
        sh_grid_prewarm(g);
        lm->owned_default_grid = g;
    }
    return lm->owned_default_grid;
}

static const ShUnitDefEntry *resolve_chess_def(const ShLiveMatch *lm, int32_t chess_idx) {
    if (!lm || !lm->gd || chess_idx < 0 || chess_idx >= SH_MAX_CHESS_DEFS) return NULL;
    if (lm->has_chess_def_ids) {
        int32_t did = lm->chess_def_ids[chess_idx];
        if (did >= 0) {
            const ShUnitDefEntry *e = sh_gd_get_unit(lm->gd, did);
            if (e) return e;
        }
    }
    const ShUnitDefEntry *e = sh_gd_get_unit(lm->gd, chess_idx);
    if (e) return e;
    return sh_gd_get_unit(lm->gd, chess_idx + 1);
}

static bool chess_is_ranged(const ShLiveMatch *lm, int32_t chess_idx) {
    const ShUnitDefEntry *gd_e = resolve_chess_def(lm, chess_idx);
    if (gd_e) return gd_e->profile.ranged;
    if (lm && lm->match.catalog && chess_idx >= 0 && chess_idx < lm->match.catalog->num_chess) {
        return lm->match.catalog->chess[chess_idx].position == 1u;
    }
    return false;
}

static const char *resolve_chess_id_str(const ShLiveMatch *lm, int32_t chess_idx, char tmp[32]) {
    const ShUnitDefEntry *gd_e = resolve_chess_def(lm, chess_idx);
    if (gd_e && gd_e->id_str[0] != '\0') return gd_e->id_str;
    ShJsonBuf jb;
    jbuf_init(&jb, tmp, 32u);
    JBUF_LIT(&jb, "chess_");
    jbuf_i64(&jb, chess_idx);
    jbuf_finish(&jb);
    return tmp;
}

static const char *resolve_item_id_str(const ShLiveMatch *lm, int32_t item_idx, char tmp[32]) {
    if (lm && lm->cfg.item_id_strs && item_idx >= 0 &&
        item_idx < lm->match.item_pool.num_items &&
        lm->cfg.item_id_strs[item_idx] && lm->cfg.item_id_strs[item_idx][0] != '\0') {
        return lm->cfg.item_id_strs[item_idx];
    }
    ShJsonBuf jb;
    jbuf_init(&jb, tmp, 32u);
    JBUF_LIT(&jb, "item_");
    jbuf_i64(&jb, item_idx);
    jbuf_finish(&jb);
    return tmp;
}

static const char *resolve_bond_id_str(const ShLiveMatch *lm, int32_t bond_idx, char tmp[32]) {
    if (lm && lm->cfg.bond_id_strs && lm->match.catalog &&
        bond_idx >= 0 && bond_idx < lm->match.catalog->num_bonds &&
        lm->cfg.bond_id_strs[bond_idx] && lm->cfg.bond_id_strs[bond_idx][0] != '\0') {
        return lm->cfg.bond_id_strs[bond_idx];
    }
    ShJsonBuf jb;
    jbuf_init(&jb, tmp, 32u);
    JBUF_LIT(&jb, "bond_");
    jbuf_i64(&jb, bond_idx);
    jbuf_finish(&jb);
    return tmp;
}

static const char *resolve_band_id_str(const ShLiveMatch *lm, int32_t seat, char tmp[32]) {
    if (!seat_valid(lm, seat)) return NULL;
    const ShLiveSeat *ls = &lm->seats[seat];
    if (ls->band_id < 0) return NULL;
    if (ls->band_id_str[0] != '\0') return ls->band_id_str;
    if (lm->cfg.band_id_strs && ls->band_id < lm->cfg.num_bands &&
        lm->cfg.band_id_strs[ls->band_id] && lm->cfg.band_id_strs[ls->band_id][0] != '\0') {
        return lm->cfg.band_id_strs[ls->band_id];
    }
    ShJsonBuf jb;
    jbuf_init(&jb, tmp, 32u);
    JBUF_LIT(&jb, "band_");
    jbuf_i64(&jb, ls->band_id);
    jbuf_finish(&jb);
    return tmp;
}

static const char *seat_status_str(const ShLiveMatch *lm, int32_t seat) {
    if (!seat_valid(lm, seat)) return "done";
    const ShMatchPlayer *p = &lm->match.players[seat];
    const ShLiveSeat *ls = &lm->seats[seat];
    if (ls->left) return "left";
    if (p->eliminated) return "dead";
    switch (lm->phase) {
        case SH_PHASE_INFO_CHECK:
            return p->ready ? "ready" : "deciding";
        case SH_PHASE_BAND_DRAFT:
            return ls->band_id >= 0 ? "ready" : "deciding";
        case SH_PHASE_CUSTOM_CHECK:
            return ls->diy_bring_confirmed ? "ready" : "deciding";
        case SH_PHASE_SP_DRAFT:
            return ls->sp_id >= 0 ? "ready" : "deciding";
        case SH_PHASE_ROUND_START:
            return "acting";
        case SH_PHASE_PREP:
            return p->ready ? "ready" : "acting";
        case SH_PHASE_COMBAT:
        case SH_PHASE_FINAL_ASSAULT:
        case SH_PHASE_HIDDEN_CORE: {
            const ShBattle *sb = lm_battle_of_seat(lm, seat);
            return (sb && !sb->finished) ? "combat" : "done";
        }
        case SH_PHASE_UNITE:
            return (lm->unite_battle && !lm->unite_battle->finished) ? "combat" : "done";
        default:
            return "done";
    }
}

static int32_t count_elite_units_p(const ShMatchPlayer *p) {
    int32_t n = 0;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (p->board[i].active && p->board[i].kind == SH_PIECE_CHESS && p->board[i].star >= 2) n++;
    }
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (p->hand[i].active && p->hand[i].kind == SH_PIECE_CHESS && p->hand[i].star >= 2) n++;
    }
    for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) {
        if (p->bench[i].active && p->bench[i].kind == SH_PIECE_CHESS && p->bench[i].star >= 2) n++;
    }
    return n;
}

static int32_t calc_bond_tier(const ShMatchCatalog *cat, int32_t b, uint8_t count, bool active) {
    if (!cat || b < 0 || b >= cat->num_bonds) return active ? 1 : 0;
    const ShBondDef *bd = &cat->bonds[b];
    int32_t tier = 0;
    for (uint8_t k = 0; k < bd->threshold_cnt && k < 4u; k++) {
        if (count >= bd->thresholds[k]) tier++;
    }
    if (tier == 0 && active) tier = 1;
    return tier;
}

static bool all_alive_humans_ready(const ShLiveMatch *lm) {
    bool has_human = false;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        if (!lm->match.players[s].is_bot) {
            has_human = true;
            if (!lm->match.players[s].ready) return false;
        }
    }
    return has_human;
}

static bool all_alive_seats_ready(const ShLiveMatch *lm) {
    bool any_alive = false;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        any_alive = true;
        if (!lm->match.players[s].ready) return false;
    }
    return any_alive;
}

static bool all_alive_humans_picked_band(const ShLiveMatch *lm) {
    bool has_human = false;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        if (!lm->match.players[s].is_bot) {
            has_human = true;
            if (lm->seats[s].band_id < 0) return false;
        }
    }
    return has_human;
}

static bool all_alive_seats_picked_band(const ShLiveMatch *lm) {
    bool any_alive = false;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        any_alive = true;
        if (lm->seats[s].band_id < 0) return false;
    }
    return any_alive;
}

static bool all_alive_humans_picked_sp(const ShLiveMatch *lm) {
    bool has_human = false;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        if (!lm->match.players[s].is_bot) {
            has_human = true;
            if (lm->seats[s].sp_id < 0) return false;
        }
    }
    return has_human;
}

static bool all_alive_seats_picked_sp(const ShLiveMatch *lm) {
    bool any_alive = false;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        any_alive = true;
        if (lm->seats[s].sp_id < 0) return false;
    }
    return any_alive;
}

static int32_t count_alive_seats(const ShLiveMatch *lm) {
    int32_t n = 0;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (seat_alive(lm, s)) n++;
    }
    return n;
}

static void clear_all_ready(ShLiveMatch *lm) {
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        lm->match.players[s].ready = 0;
    }
}

/* =========================================================================
 * Full Match Rules, SP_DRAFT, Band & Combat Lifecycle Helpers
 * ========================================================================= */

static int32_t parse_difficulty_idx(const char *diff) {
    if (!diff || !diff[0]) return 0;
    if (strcmp(diff, "ABYSS") == 0 || strcmp(diff, "abyss") == 0) return 3;
    if (strcmp(diff, "HARD") == 0 || strcmp(diff, "hard") == 0) return 2;
    if (strcmp(diff, "NORMAL") == 0 || strcmp(diff, "normal") == 0) return 1;
    return 0;
}

static bool live_is_sp_round(const ShLiveMatch *lm, int32_t round) {
    if (!lm || !lm->rules_catalog || !lm->mode_id[0]) return false;
    const ShSpDraftCatalog *sp = &lm->rules_catalog->sp;
    for (int32_t i = 0; i < sp->schedule_count; i++) {
        if (strcmp(sp->schedules[i].mode_id, lm->mode_id) == 0) {
            for (int32_t j = 0; j < sp->schedules[i].round_count; j++) {
                if (sp->schedules[i].rounds[j].round == round) return true;
            }
            return false;
        }
    }
    return false;
}

static int32_t official_round_income(int32_t round) {
    int32_t v = 3 + round;
    if (v < 4) v = 4;
    if (v > 12) v = 12;
    return v;
}

static void sync_team_lp_from_seats(ShLiveMatch *lm) {
    if (!lm || !lm->data_store || lm->cfg.team_lp > 0) return;
    int32_t sum = 0;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (seat_alive(lm, s) && lm->match.players[s].hp > 0) {
            sum += lm->match.players[s].hp;
        }
    }
    lm->team_lp = sum;
    if (sum > lm->team_max_lp) lm->team_max_lp = sum;
}

static void sync_seat_bonds(ShLiveMatch *lm, int32_t seat) {
    if (!seat_valid(lm, seat)) return;
    bool real_bonds = (lm->data_store != NULL || lm->cfg.bond_id_strs != NULL);
    if (lm->rules_rt) {
        sh_bonds_recompute_ext(lm->rules_rt, seat);
    }
    if (!real_bonds || !lm->rules_rt) {
        sh_match_recalc_bonds(&lm->match, seat);
    }
}

static void apply_seat_band(ShLiveMatch *lm, int32_t seat, int32_t slot, const char *opt_str) {
    if (!seat_valid(lm, seat)) return;
    ShLiveSeat *ls = &lm->seats[seat];
    int32_t resolved_slot = slot;
    const char *band_str = (opt_str && opt_str[0]) ? opt_str : NULL;

    if (band_str && lm->cfg.band_id_strs) {
        for (int32_t i = 0; i < lm->cfg.num_bands; i++) {
            if (lm->cfg.band_id_strs[i] && strcmp(lm->cfg.band_id_strs[i], band_str) == 0) {
                resolved_slot = i;
                break;
            }
        }
    }
    if (!band_str && resolved_slot >= 0 && resolved_slot < lm->cfg.num_bands &&
        lm->cfg.band_id_strs && lm->cfg.band_id_strs[resolved_slot] &&
        lm->cfg.band_id_strs[resolved_slot][0]) {
        band_str = lm->cfg.band_id_strs[resolved_slot];
    }
    if (resolved_slot < 0) resolved_slot = 0;

    ls->band_id = resolved_slot;
    if (band_str) {
        copy_str_bounded(ls->band_id_str, sizeof(ls->band_id_str), band_str);
    } else {
        ls->band_id_str[0] = '\0';
    }

    if (lm->rules_rt && lm->rules_catalog) {
        const char *rules_band = band_str;
        if (rules_band && sh_rules_find_band(lm->rules_catalog, rules_band) < 0) {
            rules_band = NULL;
        }
        if (rules_band) {
            int32_t prev_hp = lm->match.players[seat].hp;
            (void)sh_match_rules_set_band(lm->rules_rt, seat, rules_band);
            if (lm->cfg.team_lp > 0 && prev_hp > lm->match.players[seat].hp) {
                /* Preserve explicit caller HP budget when set higher than band default */
                lm->match.players[seat].hp = prev_hp;
            }
            sync_team_lp_from_seats(lm);
        }
    }
}

static ShLiveErr live_sp_pick_card(ShLiveMatch *lm, int32_t seat, int32_t card_idx) {
    if (!seat_valid(lm, seat)) return SH_LIVE_ERR_INVALID_SEAT;
    ShLiveSeat *ls = &lm->seats[seat];
    ShMatchPlayer *p = &lm->match.players[seat];

    if (lm->rules_rt && lm->rules_rt->sp.active) {
        if (card_idx < 0 || card_idx >= lm->rules_rt->sp.card_count) {
            return SH_LIVE_ERR_BAD_SLOT;
        }
        ShMatchErr merr = sh_sp_draft_pick(lm->rules_rt, seat, card_idx);
        if (merr != SH_MATCH_OK) {
            /* If card already taken in concurrent draft, retry with allow_repeat fallback? No: return error */
            return map_match_err(merr);
        }
        ls->sp_id = card_idx;
        p->ready = 1;
        sync_seat_bonds(lm, seat);
        return SH_LIVE_OK;
    }

    if (card_idx < 0 || card_idx >= lm->cfg.num_sps) return SH_LIVE_ERR_BAD_SLOT;
    ls->sp_id = card_idx;
    p->ready = 1;
    return SH_LIVE_OK;
}

static void live_sp_auto_pick_seat(ShLiveMatch *lm, int32_t seat) {
    if (!seat_valid(lm, seat) || lm->seats[seat].sp_id >= 0) return;
    if (lm->rules_rt && lm->rules_rt->sp.active) {
        int32_t best = sh_sp_draft_ai_pick(lm->rules_rt, seat);
        if (best >= 0 && live_sp_pick_card(lm, seat, best) == SH_LIVE_OK) {
            return;
        }
        /* Fallback: any available card */
        for (int32_t c = 0; c < lm->rules_rt->sp.card_count; c++) {
            if (sh_sp_draft_card_available(lm->rules_rt, c, seat) &&
                live_sp_pick_card(lm, seat, c) == SH_LIVE_OK) {
                return;
            }
        }
        /* If all cards exhausted, allow repeat so seat never deadlocks */
        lm->rules_rt->sp.allow_repeat = true;
        if (lm->rules_rt->sp.card_count > 0 &&
            live_sp_pick_card(lm, seat, 0) == SH_LIVE_OK) {
            return;
        }
    }
    lm->seats[seat].sp_id = (lm->cfg.num_sps > 0)
                                ? sh_rng_int(&lm->match.rng_misc, lm->cfg.num_sps)
                                : 0;
    lm->match.players[seat].ready = 1;
}

static void teardown_seat_battle(ShLiveMatch *lm, int32_t seat) {
    if (!lm || seat < 0 || seat >= SH_MAX_PLAYER_CAPACITY) return;
    if (lm->battle_kits[seat] && lm->battle_kits[seat]->installed) {
        sh_kit_runtime_uninstall(lm->battle_kits[seat]);
    }
    if (lm->battle_systems[seat] && lm->battle_systems[seat]->active) {
        sh_combat_systems_full_detach(lm->battle_systems[seat]);
    }
    if (lm->battle_enemies[seat] && lm->battle_enemies[seat]->installed) {
        sh_enemies_full_detach(lm->battle_enemies[seat]);
    }
    if (lm->battles[seat]) {
        sh_battle_attach_hooks(lm->battles[seat], NULL);
        sh_battle_destroy(lm->battles[seat]);
        lm->battles[seat] = NULL;
    }
    if (lm->battle_buses[seat]) {
        sh_hooks_reset(lm->battle_buses[seat]);
    }
}

static void free_seat_combat_storage(ShLiveMatch *lm, int32_t seat) {
    if (!lm || seat < 0 || seat >= SH_MAX_PLAYER_CAPACITY) return;
    teardown_seat_battle(lm, seat);
    if (lm->battle_kits[seat]) {
        sh_kit_runtime_destroy(lm->battle_kits[seat]);
        lm->battle_kits[seat] = NULL;
    }
    if (lm->battle_systems[seat]) {
        free(lm->battle_systems[seat]);
        lm->battle_systems[seat] = NULL;
    }
    if (lm->battle_enemies[seat]) {
        free(lm->battle_enemies[seat]);
        lm->battle_enemies[seat] = NULL;
    }
    if (lm->battle_buses[seat]) {
        sh_hooks_destroy(lm->battle_buses[seat]);
        free(lm->battle_buses[seat]);
        lm->battle_buses[seat] = NULL;
    }
}

/* =========================================================================
 * Phase Transition Declarations
 * ========================================================================= */

static void enter_phase(ShLiveMatch *lm, ShMatchPhase next_phase, int64_t now_ms);
static void start_combat_phase(ShLiveMatch *lm, int64_t now_ms);
static void lm_parse_seat_not_owned(ShLiveMatch *lm, int32_t seat);
static void lm_resolve_seat_diy(ShLiveMatch *lm, int32_t seat, bool reset_picks);
static void lm_release_seat_pool_units(ShLiveMatch *lm, int32_t seat);
static void lm_reassign_watchers_after_departure(ShLiveMatch *lm, int32_t departed_seat);
static int32_t lm_resolve_unit_owner_seat(const ShLiveMatch *lm, const ShBattle *b,
                                          int32_t fallback_seat, const ShUnit *u);

/* =========================================================================
 * Configuration & Lifecycle
 * ========================================================================= */

static void format_mode_id_str(char out[SH_LIVE_ID_MAX], bool is_solo, int32_t diff_idx) {
    static const char *const kSingle[4] = {
        "mode_single_funny", "mode_single_normal", "mode_single_hard", "mode_single_abyss"
    };
    static const char *const kMulti[4] = {
        "mode_multi_funny", "mode_multi_normal", "mode_multi_hard", "mode_multi_abyss"
    };
    int32_t d = (diff_idx >= 0 && diff_idx < 4) ? diff_idx : 0;
    copy_str_bounded(out, SH_LIVE_ID_MAX, is_solo ? kSingle[d] : kMulti[d]);
}

static bool live_is_solo_untimed(const ShLiveMatch *lm) {
    if (!lm || !lm->gd || lm->solo_timed) return false;
    int32_t humans = 0;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!lm->match.players[s].is_bot) humans++;
    }
    return humans == 1;
}

static bool live_is_free_draft(const ShLiveMatch *lm) {
    if (!lm) return false;
    return lm->match.num_players > 1 && !live_is_solo_untimed(lm);
}

static bool live_band_taken(const ShLiveMatch *lm, const char *band_id, int32_t except_seat) {
    if (!lm || !band_id || !band_id[0]) return false;
    /* Expanded capacity (>4 players) permits duplicate bands */
    if (lm->match.num_players > 4) return false;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (s == except_seat) continue;
        if (lm->seats[s].band_id >= 0 && lm->seats[s].band_id_str[0] &&
            strcmp(lm->seats[s].band_id_str, band_id) == 0) {
            return true;
        }
        if (lm->seats[s].band_id < 0 && lm->seat_band_hold[s][0] &&
            strcmp(lm->seat_band_hold[s], band_id) == 0) {
            return true;
        }
        if (lm->seats[s].band_id < 0 && lm->match.players[s].is_bot &&
            !lm->match.players[s].eliminated && !lm->seats[s].left &&
            lm->seat_bot_bands[s][0] != '\0' &&
            strcmp(lm->seat_bot_bands[s], band_id) == 0) {
            return true;
        }
    }
    return false;
}

static bool is_funny_static_inactive_bond(const char *bond_id) {
    if (!bond_id || !bond_id[0]) return false;
    static const char *const kFunnyOff[10] = {
        "lateranoShip", "egirShip", "kazimierzShip", "skillfulShip", "arcaneShip",
        "miraShip", "investShip", "raidShip", "soloShip", "suntShip"
    };
    for (int32_t i = 0; i < 10; i++) {
        if (strcmp(bond_id, kFunnyOff[i]) == 0) return true;
    }
    return false;
}

static void draw_match_setup_rules(ShLiveMatch *lm, uint32_t seed, int32_t diff_idx,
                                   bool is_solo, const uint8_t *caller_banned,
                                   uint8_t out_banned[SH_MAX_CHESS_DEFS],
                                   bool *out_has_banned) {
    static const char *const kAllFactions[6] = {
        "FLY", "TIMES", "ELEMENT", "DOT", "INVISIBLE", "REFLECTION"
    };
    lm->faction_count = 0;
    lm->drawn_disabled_bond_mask = 0u;
    lm->static_disabled_bond_mask = 0u;
    if (out_has_banned) *out_has_banned = false;

    ShRng srng;
    uint32_t sseed = (seed ^ UINT32_C(0x5A17FACC) ^ ((uint32_t)lm->setup_revision * UINT32_C(2654435761)));
    sh_rng_init(&srng, sseed ? sseed : 1u);

    /* Draw 3 distinct factions in official sortId order whenever game data is attached */
    if (lm->gd != NULL) {
        int32_t order[6] = { 0, 1, 2, 3, 4, 5 };
        sh_rng_shuffle_i32(&srng, order, 6);
        int32_t picked[3] = { order[0], order[1], order[2] };
        /* Sort ascending to preserve official faction sortId order */
        for (int32_t i = 0; i < 3; i++) {
            for (int32_t j = i + 1; j < 3; j++) {
                if (picked[j] < picked[i]) {
                    int32_t tmp = picked[i];
                    picked[i] = picked[j];
                    picked[j] = tmp;
                }
            }
        }
        lm->faction_count = 3;
        for (int32_t i = 0; i < 3; i++) {
            copy_str_bounded(lm->factions[i], sizeof(lm->factions[i]), kAllFactions[picked[i]]);
        }
    }

    /* Draw disabledBonds & bannedChess when real data (or >= 8 bonds) is present and caller didn't override */
    const ShMatchCatalog *cat = lm->cfg.catalog;
    if (caller_banned == NULL && cat != NULL &&
        (lm->data_store != NULL || (lm->gd != NULL && cat->num_bonds >= 8)) &&
        cat->num_bonds > 0 && cat->num_chess > 0) {
        int32_t nb = cat->num_bonds < SH_MATCH_MAX_BONDS ? cat->num_bonds : SH_MATCH_MAX_BONDS;
        int32_t nc = cat->num_chess < SH_MAX_CHESS_DEFS ? cat->num_chess : SH_MAX_CHESS_DEFS;
        ShBondMeta bmeta[SH_MATCH_MAX_BONDS];
        ShChessBonds cbonds[SH_MAX_CHESS_DEFS];
        memset(bmeta, 0, sizeof(bmeta));
        memset(cbonds, 0, sizeof(cbonds));

        for (int32_t b = 0; b < nb; b++) {
            bmeta[b].id = b;
            bmeta[b].is_core = cat->bonds[b].is_core;
            bmeta[b].weight = cat->bonds[b].weight > 0 ? cat->bonds[b].weight : 1u;
            char btmp[32];
            const char *bname = NULL;
            if (lm->cfg.bond_id_strs && lm->cfg.bond_id_strs[b] && lm->cfg.bond_id_strs[b][0] != '\0') {
                bname = lm->cfg.bond_id_strs[b];
            } else if (lm->data_store && b < lm->data_store->bond_count) {
                bname = lm->data_store->bonds[b].bond_id;
            } else {
                ShJsonBuf jb;
                jbuf_init(&jb, btmp, sizeof(btmp));
                JBUF_LIT(&jb, "bond_");
                jbuf_i64(&jb, b);
                jbuf_finish(&jb);
                bname = btmp;
            }
            bmeta[b].static_off = (diff_idx == 0 && is_funny_static_inactive_bond(bname)) ? 1u : 0u;
        }

        for (int32_t c = 0; c < nc; c++) {
            cbonds[c].chess_id = c;
            int32_t bc = cat->chess[c].bond_count;
            if (bc > 4) bc = 4;
            cbonds[c].bond_count = bc;
            for (int32_t k = 0; k < bc; k++) {
                cbonds[c].bonds[k] = (int32_t)cat->chess[c].bonds[k];
            }
        }

        int32_t n_core = (diff_idx == 0) ? 0 : 3;
        int32_t n_addon = (diff_idx == 0) ? 1 : 4;
        bool is_reg_draw = (lm->cfg.version_str && strstr(lm->cfg.version_str, "act3") != NULL);
        lm->regulation_bond_draw = is_reg_draw;
        lm->has_bond_choice = false;
        lm->bond_choice_group_len = 0;
        lm->bond_choice_picked = 0;
        lm->base_drawn_bond_mask = 0u;

        ShDisabledBondsResult bres;
        sh_draw_disabled_bonds(bmeta, nb, cbonds, nc, n_core, n_addon,
                               is_reg_draw, is_solo, &srng, &bres);

        for (int32_t i = 0; i < bres.drawn_count; i++) {
            int32_t bid = bres.drawn[i];
            if (bid >= 0 && bid < SH_MATCH_MAX_BONDS) {
                lm->drawn_disabled_bond_mask |= (UINT32_C(1) << (uint32_t)bid);
            }
        }
        lm->base_drawn_bond_mask = lm->drawn_disabled_bond_mask;
        for (int32_t i = 0; i < bres.static_off_count; i++) {
            int32_t bid = bres.static_off[i];
            if (bid >= 0 && bid < SH_MATCH_MAX_BONDS) {
                lm->static_disabled_bond_mask |= (UINT32_C(1) << (uint32_t)bid);
            }
        }

        if (is_reg_draw && bres.has_choice && bres.choice_group_len > 0) {
            int32_t glen = bres.choice_group_len < SH_MATCH_MAX_BONDS ? bres.choice_group_len : SH_MATCH_MAX_BONDS;
            lm->has_bond_choice = true;
            lm->bond_choice_group_len = glen;
            lm->bond_choice_picked = 0; /* Official default: group 0 lit when INFO_CHECK opens */
            for (int32_t g = 0; g < 2; g++) {
                for (int32_t k = 0; k < glen; k++) {
                    lm->bond_choice_groups[g][k] = bres.choice_groups[g][k];
                }
            }
            /* Group 1 is disabled when group 0 is active */
            for (int32_t k = 0; k < glen; k++) {
                int32_t bid = lm->bond_choice_groups[1][k];
                if (bid >= 0 && bid < SH_MATCH_MAX_BONDS) {
                    lm->drawn_disabled_bond_mask |= (UINT32_C(1) << (uint32_t)bid);
                }
            }
            int32_t drawn_ids[SH_MATCH_MAX_BONDS];
            int32_t drawn_cnt = 0;
            int32_t static_ids[SH_MATCH_MAX_BONDS];
            int32_t static_cnt = 0;
            for (int32_t b = 0; b < nb; b++) {
                if (lm->drawn_disabled_bond_mask & (UINT32_C(1) << (uint32_t)b)) drawn_ids[drawn_cnt++] = b;
                if (lm->static_disabled_bond_mask & (UINT32_C(1) << (uint32_t)b)) static_ids[static_cnt++] = b;
            }
            int32_t banned_ids[SH_MAX_CHESS_DEFS];
            int32_t banned_cnt = sh_banned_chess_for_bonds(
                bmeta, nb, cbonds, nc, drawn_ids, drawn_cnt, static_ids, static_cnt,
                true, banned_ids, SH_MAX_CHESS_DEFS);
            if (out_banned) {
                memset(out_banned, 0, SH_MAX_CHESS_DEFS);
                for (int32_t i = 0; i < banned_cnt; i++) {
                    int32_t cid = banned_ids[i];
                    if (cid >= 0 && cid < SH_MAX_CHESS_DEFS) out_banned[cid] = 1u;
                }
                if (out_has_banned) *out_has_banned = true;
            }
        } else if (out_banned) {
            memset(out_banned, 0, SH_MAX_CHESS_DEFS);
            for (int32_t i = 0; i < bres.banned_count; i++) {
                int32_t cid = bres.banned[i];
                if (cid >= 0 && cid < SH_MAX_CHESS_DEFS) {
                    out_banned[cid] = 1u;
                }
            }
            if (out_has_banned) *out_has_banned = true;
        }
    }
}

static void apply_regulation_bond_group(ShLiveMatch *lm, int32_t idx) {
    if (!lm || !lm->has_bond_choice || idx < 0 || idx > 1) return;
    const ShMatchCatalog *cat = lm->match.catalog;
    if (!cat || cat->num_bonds <= 0 || cat->num_chess <= 0) return;

    lm->bond_choice_picked = idx;
    lm->drawn_disabled_bond_mask = lm->base_drawn_bond_mask;
    int32_t off_g = 1 - idx;
    for (int32_t k = 0; k < lm->bond_choice_group_len && k < SH_MATCH_MAX_BONDS; k++) {
        int32_t bid = lm->bond_choice_groups[off_g][k];
        if (bid >= 0 && bid < SH_MATCH_MAX_BONDS) {
            lm->drawn_disabled_bond_mask |= (UINT32_C(1) << (uint32_t)bid);
        }
    }
    lm->match.disabled_bond_mask = lm->drawn_disabled_bond_mask | lm->static_disabled_bond_mask;

    int32_t nb = cat->num_bonds < SH_MATCH_MAX_BONDS ? cat->num_bonds : SH_MATCH_MAX_BONDS;
    int32_t nc = cat->num_chess < SH_MAX_CHESS_DEFS ? cat->num_chess : SH_MAX_CHESS_DEFS;
    ShBondMeta bmeta[SH_MATCH_MAX_BONDS];
    ShChessBonds cbonds[SH_MAX_CHESS_DEFS];
    memset(bmeta, 0, sizeof(bmeta));
    memset(cbonds, 0, sizeof(cbonds));
    int32_t drawn_ids[SH_MATCH_MAX_BONDS], drawn_cnt = 0;
    int32_t static_ids[SH_MATCH_MAX_BONDS], static_cnt = 0;
    for (int32_t b = 0; b < nb; b++) {
        bmeta[b].id = b;
        bmeta[b].is_core = cat->bonds[b].is_core;
        bmeta[b].weight = cat->bonds[b].weight > 0 ? cat->bonds[b].weight : 1u;
        bmeta[b].static_off = (lm->static_disabled_bond_mask & (UINT32_C(1) << (uint32_t)b)) ? 1u : 0u;
        if (lm->drawn_disabled_bond_mask & (UINT32_C(1) << (uint32_t)b)) drawn_ids[drawn_cnt++] = b;
        if (bmeta[b].static_off) static_ids[static_cnt++] = b;
    }
    for (int32_t c = 0; c < nc; c++) {
        cbonds[c].chess_id = c;
        int32_t bc = cat->chess[c].bond_count < 4 ? cat->chess[c].bond_count : 4;
        cbonds[c].bond_count = bc;
        for (int32_t k = 0; k < bc; k++) cbonds[c].bonds[k] = (int32_t)cat->chess[c].bonds[k];
    }
    int32_t banned_ids[SH_MAX_CHESS_DEFS];
    int32_t banned_cnt = sh_banned_chess_for_bonds(
        bmeta, nb, cbonds, nc, drawn_ids, drawn_cnt, static_ids, static_cnt,
        true, banned_ids, SH_MAX_CHESS_DEFS);
    uint8_t is_ban[SH_MAX_CHESS_DEFS];
    memset(is_ban, 0, sizeof(is_ban));
    for (int32_t i = 0; i < banned_cnt; i++) {
        if (banned_ids[i] >= 0 && banned_ids[i] < SH_MAX_CHESS_DEFS) is_ban[banned_ids[i]] = 1u;
    }
    for (int32_t c = 0; c < lm->match.pool.num_chess && c < SH_MAX_CHESS_DEFS; c++) {
        lm->match.pool.entries[c].active = is_ban[c] ? 0u : 1u;
    }
}

void sh_live_match_config_default(ShLiveMatchConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->match_id = 1u;
    cfg->seed = 1u;
    cfg->num_players = 1;
    cfg->max_rounds = 0;   /* 0 = auto (9 FUNNY / 14 NORMAL+ when gd != NULL; 5 synthetic) */
    cfg->boss_round = -1;  /* -1 = auto (= max_rounds) */
    cfg->team_lp = 0;
    cfg->shared_boss_hp = 0.0;
    cfg->num_bands = SH_LIVE_DEFAULT_NUM_BANDS;
    cfg->num_sps = SH_LIVE_DEFAULT_NUM_SPS;
    cfg->snap_hz = SH_LIVE_DEFAULT_SNAP_HZ;
    cfg->battle_time_limit = SH_LIVE_DEFAULT_BATTLE_LIMIT_S;
    cfg->max_ticks_per_step = SH_LIVE_DEFAULT_MAX_TICKS_STEP;
    cfg->info_check_ms = SH_LIVE_DEFAULT_INFO_CHECK_MS;
    cfg->band_draft_ms = SH_LIVE_DEFAULT_BAND_DRAFT_MS;
    cfg->custom_check_ms = 30000;
    cfg->sp_draft_ms = SH_LIVE_DEFAULT_SP_DRAFT_MS;
    cfg->prep_ms = SH_LIVE_DEFAULT_PREP_MS;
    cfg->combat_timeout_ms = SH_LIVE_DEFAULT_COMBAT_LIMIT_MS;
    cfg->result_ms = SH_LIVE_DEFAULT_RESULT_MS;
    cfg->start_ms = 0;
}

ShLiveErr sh_live_match_init(ShLiveMatch *lm, const ShLiveMatchConfig *cfg) {
    if (!lm || !cfg || !cfg->catalog) return SH_LIVE_ERR_INVALID_ARG;
    if (cfg->num_players < 1 || cfg->num_players > SH_MAX_PLAYER_CAPACITY) {
        return SH_LIVE_ERR_INVALID_ARG;
    }

    memset(lm, 0, sizeof(*lm));
    lm->pending_emote_seat = -1;
    lm->pending_bond_plan_seat = -1;
    lm->cfg = *cfg;
    lm->gd = cfg->gd;
    lm->data_store = cfg->data_store;

    bool is_solo = (cfg->num_players <= 1);
    if (cfg->difficulty && cfg->difficulty[0] != '\0') {
        copy_str_bounded(lm->difficulty, sizeof(lm->difficulty), cfg->difficulty);
    } else {
        copy_str_bounded(lm->difficulty, sizeof(lm->difficulty), is_solo ? "FUNNY" : "NORMAL");
    }
    int32_t diff_idx = parse_difficulty_idx(lm->difficulty);

    if (cfg->mode_id && cfg->mode_id[0] != '\0') {
        copy_str_bounded(lm->mode_id, sizeof(lm->mode_id), cfg->mode_id);
    } else {
        format_mode_id_str(lm->mode_id, is_solo, diff_idx);
    }

    if (lm->cfg.max_rounds <= 0) {
        if (cfg->gd != NULL) {
            lm->cfg.max_rounds = (diff_idx == 0) ? 9 : 14;
        } else {
            lm->cfg.max_rounds = SH_LIVE_DEFAULT_MAX_ROUNDS;
        }
    }
    if (lm->cfg.boss_round < 0) lm->cfg.boss_round = lm->cfg.max_rounds;
    if (lm->cfg.num_bands <= 0) lm->cfg.num_bands = SH_LIVE_DEFAULT_NUM_BANDS;
    if (lm->cfg.num_sps <= 0) lm->cfg.num_sps = SH_LIVE_DEFAULT_NUM_SPS;
    if (lm->cfg.snap_hz <= 0.0) lm->cfg.snap_hz = SH_LIVE_DEFAULT_SNAP_HZ;
    if (lm->cfg.battle_time_limit <= 0.0) lm->cfg.battle_time_limit = SH_LIVE_DEFAULT_BATTLE_LIMIT_S;
    if (lm->cfg.info_check_ms <= 0) lm->cfg.info_check_ms = SH_LIVE_DEFAULT_INFO_CHECK_MS;
    if (lm->cfg.band_draft_ms <= 0) lm->cfg.band_draft_ms = SH_LIVE_DEFAULT_BAND_DRAFT_MS;
    if (lm->cfg.custom_check_ms <= 0) lm->cfg.custom_check_ms = 30000;
    if (lm->cfg.sp_draft_ms <= 0) lm->cfg.sp_draft_ms = SH_LIVE_DEFAULT_SP_DRAFT_MS;
    if (lm->cfg.prep_ms <= 0) lm->cfg.prep_ms = SH_LIVE_DEFAULT_PREP_MS;
    if (lm->cfg.combat_timeout_ms <= 0) lm->cfg.combat_timeout_ms = SH_LIVE_DEFAULT_COMBAT_LIMIT_MS;
    if (lm->cfg.result_ms <= 0) lm->cfg.result_ms = SH_LIVE_DEFAULT_RESULT_MS;

    uint8_t drawn_banned[SH_MAX_CHESS_DEFS];
    bool has_drawn_banned = false;
    draw_match_setup_rules(lm, cfg->seed, diff_idx, is_solo, cfg->banned_chess_flags,
                           drawn_banned, &has_drawn_banned);

    ShMatchErr merr = sh_match_init(&lm->match, cfg->catalog,
                                    cfg->match_id, cfg->seed,
                                    cfg->num_players, cfg->player_ids,
                                    cfg->is_bot_flags, cfg->init_item_pool,
                                    has_drawn_banned ? drawn_banned : cfg->banned_chess_flags);
    if (merr != SH_MATCH_OK) return map_match_err(merr);
    lm->match.disabled_bond_mask = lm->drawn_disabled_bond_mask | lm->static_disabled_bond_mask;
    if ((cfg->exp_flags & SH_EXP_STATIC_POOL_SPLIT) != 0u &&
        (cfg->exp_flags & SH_EXP_DISABLE_SHARED) == 0u &&
        lm->match.num_players >= 2) {
        (void)sh_match_enable_static_pool_split(&lm->match);
    }

    lm->match_seed = cfg->seed;
    lm->is_test = cfg->is_test || ((cfg->exp_flags & SH_EXP_CONSOLE) != 0u);
    lm->round = 1;
    lm->match.round = 1;
    lm->max_rounds = lm->cfg.max_rounds;
    lm->boss_round = lm->cfg.boss_round;
    lm->combat_speed = 1;

    int32_t default_lp = (cfg->team_lp > 0)
                             ? cfg->team_lp
                             : (cfg->catalog->default_hp > 0 ? cfg->catalog->default_hp : 28);
    lm->team_lp = default_lp;
    lm->team_max_lp = default_lp;

    double boss_hp = (cfg->shared_boss_hp > 0.0)
                         ? cfg->shared_boss_hp
                         : (12000.0 * (double)cfg->num_players);
    lm->shared_boss_hp = boss_hp;
    lm->shared_boss_max_hp = boss_hp;

    lm->shared_grid = cfg->shared_grid;
    lm->shared_wave = cfg->shared_wave;
    lm->boss_wave = cfg->boss_wave;
    lm->battle_pool = cfg->battle_pool;
    lm->state_delta = cfg->state_delta;
    lm->opkit_registry = cfg->opkit_registry ? cfg->opkit_registry : get_default_opkit_registry();

    for (int32_t i = 0; i < SH_MAX_CHESS_DEFS; i++) lm->chess_def_ids[i] = -1;
    if (cfg->chess_def_ids && cfg->catalog->num_chess > 0) {
        int32_t nc = cfg->catalog->num_chess < SH_MAX_CHESS_DEFS ? cfg->catalog->num_chess : SH_MAX_CHESS_DEFS;
        for (int32_t i = 0; i < nc; i++) lm->chess_def_ids[i] = cfg->chess_def_ids[i];
        lm->has_chess_def_ids = true;
    }

    for (int32_t s = 0; s < cfg->num_players; s++) {
        ShLiveSeat *ls = &lm->seats[s];
        ls->band_id = -1;
        ls->sp_id = -1;
        ls->choice_id = -1;
        ls->watch_seat = s;
        ls->last_snap_tick = -999999;
        ls->last_sync_tick = -999999;
        ls->connected = true;
        ls->autoplay = (lm->match.players[s].is_bot != 0);
        lm->last_ack[s] = 0u;

        if (cfg->player_id_strs && cfg->player_id_strs[s] && cfg->player_id_strs[s][0] != '\0') {
            copy_str_bounded(lm->player_ids[s], sizeof(lm->player_ids[s]), cfg->player_id_strs[s]);
        } else {
            ShJsonBuf pid_jb;
            jbuf_init(&pid_jb, lm->player_ids[s], sizeof(lm->player_ids[s]));
            JBUF_LIT(&pid_jb, "p_");
            jbuf_u64(&pid_jb, lm->match.players[s].player_id);
            jbuf_finish(&pid_jb);
        }

        if (cfg->player_names && cfg->player_names[s] && cfg->player_names[s][0] != '\0') {
            copy_str_bounded(lm->player_names[s], sizeof(lm->player_names[s]), cfg->player_names[s]);
        } else {
            ShJsonBuf nm_jb;
            jbuf_init(&nm_jb, lm->player_names[s], sizeof(lm->player_names[s]));
            if (lm->match.players[s].is_bot) {
                JBUF_LIT(&nm_jb, "Bot ");
                jbuf_i64(&nm_jb, s + 1);
            } else {
                JBUF_LIT(&nm_jb, "Doctor ");
                jbuf_i64(&nm_jb, s + 1);
            }
            jbuf_finish(&nm_jb);
        }
    }

    if (diff_idx == 0 && cfg->data_store != NULL) {
        int32_t m01_idx = sh_data_find_stage(cfg->data_store, "act3autochess_m01");
        if (m01_idx < 0) m01_idx = sh_data_find_stage(cfg->data_store, "act1autochess_m01");
        if (m01_idx >= 0) {
            copy_str_bounded(lm->stage_id, sizeof(lm->stage_id), cfg->data_store->stages[m01_idx].id);
            lm->shared_grid = &cfg->data_store->stages[m01_idx].grid;
        } else {
            copy_str_bounded(lm->stage_id, sizeof(lm->stage_id),
                             (cfg->stage_id && cfg->stage_id[0] != '\0') ? cfg->stage_id : "act1autochess_m01");
        }
    } else {
        copy_str_bounded(lm->stage_id, sizeof(lm->stage_id),
                         (cfg->stage_id && cfg->stage_id[0] != '\0') ? cfg->stage_id : "act1autochess_m01");
    }
    copy_str_bounded(lm->boss_id, sizeof(lm->boss_id),
                     (cfg->boss_id && cfg->boss_id[0] != '\0') ? cfg->boss_id : "boss_1");
    if (cfg->hidden_boss_id && cfg->hidden_boss_id[0] != '\0') {
        copy_str_bounded(lm->hidden_boss_id, sizeof(lm->hidden_boss_id), cfg->hidden_boss_id);
    } else if (diff_idx >= 1 && cfg->data_store != NULL) {
        copy_str_bounded(lm->hidden_boss_id, sizeof(lm->hidden_boss_id), "boss_8");
    } else {
        lm->hidden_boss_id[0] = '\0';
    }
    if (cfg->hidden_round > 0) {
        lm->hidden_round = cfg->hidden_round;
    } else if (diff_idx >= 1 && lm->boss_round > 0 && cfg->gd != NULL) {
        lm->hidden_round = lm->max_rounds + 1;
    } else {
        lm->hidden_round = 0;
    }
    lm->setup_revision = 0;
    lm->paused = false;
    lm->match_started_ms = cfg->start_ms;
    lm->battle_seq = 0u;
    lm->b_start_pending = false;

    /* Initialize full gameplay rules catalog & runtime (SP_DRAFT, 40 Bands, 115 Items, 249 Garrisons, Hidden Core) */
    if (cfg->rules_catalog) {
        lm->rules_catalog = cfg->rules_catalog;
        lm->owned_rules_catalog = NULL;
    } else if (cfg->data_dir && cfg->data_dir[0] != '\0') {
        lm->owned_rules_catalog = sh_match_rules_catalog_load_dir(cfg->data_dir);
        lm->rules_catalog = lm->owned_rules_catalog;
    } else {
        lm->owned_rules_catalog = sh_match_rules_catalog_create_default();
        lm->rules_catalog = lm->owned_rules_catalog;
    }
    if (lm->rules_catalog) {
        lm->rules_rt = sh_match_rules_runtime_create(
            lm->rules_catalog, &lm->match, cfg->seed, lm->mode_id, lm->stage_id);
        if (lm->rules_rt) {
            lm->rules_rt->layer_cap_off = ((cfg->exp_flags & SH_EXP_DISABLE_LAYER_CAP) != 0u);
            lm->rules_rt->unite_humans_first = ((cfg->exp_flags & SH_EXP_UNITE_HUMANS_FIRST) != 0u);
            /* Bind compact chess & item indices into rules runtime */
            for (int32_t ci = 0; ci < cfg->catalog->num_chess && ci < SH_MAX_CHESS_DEFS; ci++) {
                const ShUnitDefEntry *ge = resolve_chess_def(lm, ci);
                if (ge && ge->id_str[0] != '\0') {
                    sh_match_rules_bind_chess(lm->rules_rt, ci, ge->id_str);
                }
            }
            for (int32_t ii = 0; ii < lm->match.item_pool.num_items && ii < SH_MAX_ITEM_DEFS; ii++) {
                const char *iid = NULL;
                if (cfg->item_id_strs && cfg->item_id_strs[ii] && cfg->item_id_strs[ii][0] != '\0') {
                    iid = cfg->item_id_strs[ii];
                } else if (lm->data_store && ii < lm->data_store->item_count) {
                    iid = lm->data_store->items[ii].id;
                }
                if (iid) {
                    sh_match_rules_bind_item(lm->rules_rt, ii, iid);
                }
            }

            /* Configure Hidden Core eligibility & boss pool parameters */
            bool has_human = false, has_bot = false;
            for (int32_t s = 0; s < cfg->num_players; s++) {
                if (lm->match.players[s].is_bot) has_bot = true;
                else has_human = true;
            }
            sh_hidden_core_init(&lm->rules_rt->hidden_core, lm->rules_catalog,
                                diff_idx, is_solo, false, has_human && has_bot,
                                lm->boss_id,
                                lm->hidden_boss_id[0] ? lm->hidden_boss_id : "boss_8");
            if (lm->boss_round > 0) lm->rules_rt->hidden_core.boss_round = lm->boss_round;
            if (lm->hidden_round > 0 && diff_idx >= 1) {
                lm->rules_rt->hidden_core.hidden_round = lm->hidden_round;
            }
            if (lm->data_store) {
                if (lm->data_store->config.hidden_core_single > 0) {
                    lm->rules_rt->hidden_core.single_threshold = lm->data_store->config.hidden_core_single;
                }
                if (lm->data_store->config.hidden_core_multi > 0) {
                    lm->rules_rt->hidden_core.multi_threshold = lm->data_store->config.hidden_core_multi;
                }
            }
        }
    }

    sh_wire_tracker_init(&lm->wire, 1.0, lm->cfg.snap_hz, cfg->start_ms);
    sh_ev_ring_init(&lm->events);

    if (cfg->version_str && cfg->version_str[0]) {
        copy_str_bounded(lm->version_str, sizeof(lm->version_str), cfg->version_str);
    }
    if (cfg->cs_str && cfg->cs_str[0]) {
        copy_str_bounded(lm->cs_str, sizeof(lm->cs_str), cfg->cs_str);
    }
    lm->ai_picks_last = cfg->ai_picks_last;
    lm->pending_kicked_seat = -1;
    lm->pending_afk_removed_seat = -1;
    lm->last_b_pool_hp_sent = -1;
    lm->last_b_pool_team_lp_sent = -1;
    for (int32_t s = 0; s < SH_MAX_PLAYER_CAPACITY; s++) {
        lm->seats[s].watch_pref_seat = -1;
        lm->seat_reroll_proposed_rev[s] = -1;
        lm->seat_kick_failed_round[s] = -1;
        lm->seat_boss_pair_idx[s] = -1;
        lm->seat_boss_partner[s] = -1;
    }
    for (int32_t s = 0; s < cfg->num_players && s < SH_MAX_PLAYER_CAPACITY; s++) {
        if (cfg->seat_bot_bands && cfg->seat_bot_bands[s] && cfg->seat_bot_bands[s][0]) {
            copy_str_bounded(lm->seat_bot_bands[s], sizeof(lm->seat_bot_bands[s]), cfg->seat_bot_bands[s]);
        }
        if (lm->match.players[s].is_bot) continue;
        if (cfg->seat_loadout_json && cfg->seat_loadout_json[s] && cfg->seat_loadout_json[s][0]) {
            lm->seat_loadout_json[s] = strdup(cfg->seat_loadout_json[s]);
        }
        if (cfg->seat_ops_json && cfg->seat_ops_json[s] && cfg->seat_ops_json[s][0]) {
            lm->seat_ops_json[s] = strdup(cfg->seat_ops_json[s]);
        }
        if (cfg->seat_not_owned_json && cfg->seat_not_owned_json[s] && cfg->seat_not_owned_json[s][0]) {
            lm->seat_not_owned_json[s] = strdup(cfg->seat_not_owned_json[s]);
        }
        if (cfg->seat_diy_json && cfg->seat_diy_json[s] && cfg->seat_diy_json[s][0]) {
            lm->seat_diy_json[s] = strdup(cfg->seat_diy_json[s]);
        }
        if (cfg->seat_skins_json && cfg->seat_skins_json[s] && cfg->seat_skins_json[s][0]) {
            lm->seat_skins_json[s] = strdup(cfg->seat_skins_json[s]);
        }
        lm_parse_seat_not_owned(lm, s);
        lm_resolve_seat_diy(lm, s, true);
    }

    lm->last_tick_ms = cfg->start_ms;
    enter_phase(lm, SH_PHASE_INFO_CHECK, cfg->start_ms);
    return SH_LIVE_OK;
}

void sh_live_match_deinit(ShLiveMatch *lm) {
    if (!lm) return;
    sh_match_deinit(&lm->match);
    for (int32_t s = 0; s < SH_MAX_PLAYER_CAPACITY; s++) {
        free_seat_combat_storage(lm, s);
        free(lm->seat_loadout_json[s]);   lm->seat_loadout_json[s] = NULL;
        free(lm->seat_ops_json[s]);       lm->seat_ops_json[s] = NULL;
        free(lm->seat_not_owned_json[s]); lm->seat_not_owned_json[s] = NULL;
        free(lm->seat_diy_json[s]);       lm->seat_diy_json[s] = NULL;
        free(lm->seat_skins_json[s]);     lm->seat_skins_json[s] = NULL;
        free(lm->seat_events[s]);         lm->seat_events[s] = NULL;
        free(lm->seat_vis[s]);            lm->seat_vis[s] = NULL;
        free(lm->seats[s].out_result_json); lm->seats[s].out_result_json = NULL;
    }
    free(lm->last_damage_json); lm->last_damage_json = NULL;
    lm->last_damage_len = 0u;
    if (lm->unite_battle)  { sh_battle_destroy(lm->unite_battle);  lm->unite_battle = NULL; }
    free(lm->unite_bus);     lm->unite_bus = NULL;
    if (lm->unite_kits)    { sh_kit_runtime_destroy(lm->unite_kits); lm->unite_kits = NULL; }
    free(lm->unite_enemies); lm->unite_enemies = NULL;
    free(lm->unite_systems); lm->unite_systems = NULL;
    free(lm->unite_events);  lm->unite_events = NULL;
    free(lm->unite_vis);     lm->unite_vis = NULL;
    if (lm->rules_rt) {
        sh_match_rules_runtime_destroy(lm->rules_rt);
        lm->rules_rt = NULL;
    }
    if (lm->owned_rules_catalog) {
        sh_match_rules_catalog_destroy(lm->owned_rules_catalog);
        lm->owned_rules_catalog = NULL;
    }
    lm->rules_catalog = NULL;
    if (lm->owned_default_grid) {
        sh_grid_free(lm->owned_default_grid);
        free(lm->owned_default_grid);
        lm->owned_default_grid = NULL;
    }
    free(lm->emit_buf);
    lm->emit_buf = NULL;
    lm->emit_buf_cap = 0u;
}

ShLiveMatch *sh_live_match_create(const ShLiveMatchConfig *cfg) {
    ShLiveMatch *lm = (ShLiveMatch *)calloc(1u, sizeof(ShLiveMatch));
    if (!lm) return NULL;
    if (sh_live_match_init(lm, cfg) != SH_LIVE_OK) {
        sh_live_match_deinit(lm);
        free(lm);
        return NULL;
    }
    return lm;
}

void sh_live_match_destroy(ShLiveMatch *lm) {
    if (!lm) return;
    sh_live_match_deinit(lm);
    free(lm);
}

void sh_live_match_bind_socket(ShLiveMatch *lm, int32_t seat, uint32_t socket_id) {
    if (!seat_valid(lm, seat)) return;
    lm->seats[seat].has_socket = true;
    lm->seats[seat].socket_id = socket_id;
}

void sh_live_match_unbind_socket(ShLiveMatch *lm, int32_t seat) {
    if (!seat_valid(lm, seat)) return;
    lm->seats[seat].has_socket = false;
    lm->seats[seat].socket_id = 0u;
}

void sh_live_match_set_player_identity(ShLiveMatch *lm, int32_t seat,
                                       const char *player_id_str,
                                       const char *name) {
    if (!seat_valid(lm, seat)) return;
    if (player_id_str && player_id_str[0] != '\0') {
        copy_str_bounded(lm->player_ids[seat], sizeof(lm->player_ids[seat]), player_id_str);
    }
    if (name && name[0] != '\0') {
        copy_str_bounded(lm->player_names[seat], sizeof(lm->player_names[seat]), name);
    }
}

ShLiveErr sh_live_match_set_seat_loadout(ShLiveMatch *lm, int32_t seat,
                                         const char *loadout_json, const char *ops_json) {
    if (!seat_valid(lm, seat)) return SH_LIVE_ERR_INVALID_SEAT;
    if (lm->phase != SH_PHASE_INFO_CHECK) return SH_LIVE_ERR_WRONG_PHASE;
    free(lm->seat_loadout_json[seat]);
    lm->seat_loadout_json[seat] = (loadout_json && loadout_json[0]) ? strdup(loadout_json) : NULL;
    free(lm->seat_ops_json[seat]);
    lm->seat_ops_json[seat] = (ops_json && ops_json[0]) ? strdup(ops_json) : NULL;
    lm->dirty_private_mask |= (UINT32_C(1) << (uint32_t)seat);
    return SH_LIVE_OK;
}

ShLiveErr sh_live_match_set_seat_skins(ShLiveMatch *lm, int32_t seat,
                                       const char *skins_json) {
    if (!seat_valid(lm, seat)) return SH_LIVE_ERR_INVALID_SEAT;
    if (lm->phase != SH_PHASE_INFO_CHECK) return SH_LIVE_ERR_WRONG_PHASE;
    free(lm->seat_skins_json[seat]);
    lm->seat_skins_json[seat] = (skins_json && skins_json[0]) ? strdup(skins_json) : NULL;
    lm->dirty_private_mask |= (UINT32_C(1) << (uint32_t)seat);
    return SH_LIVE_OK;
}

ShLiveErr sh_live_match_adopt_ai_seat(ShLiveMatch *lm, int32_t seat,
                                      const char *new_name) {
    if (!seat_valid(lm, seat)) return SH_LIVE_ERR_INVALID_SEAT;
    ShMatchPlayer *p = &lm->match.players[seat];
    ShLiveSeat *ls = &lm->seats[seat];
    if (!p->is_bot || ls->left || p->eliminated || lm->phase != SH_PHASE_PREP) {
        return SH_LIVE_ERR_WRONG_PHASE;
    }
    p->is_bot = 0u;
    p->ready = 0u;
    ls->connected = true;
    ls->autoplay = false;
    ls->ai_takeover_round = lm->round > 0 ? lm->round : 1;
    if (new_name && new_name[0]) {
        copy_str_bounded(lm->player_names[seat], sizeof(lm->player_names[seat]), new_name);
    }
    lm->dirty_public = true;
    lm->dirty_private_mask |= (UINT32_C(1) << (uint32_t)seat);
    return SH_LIVE_OK;
}

/* =========================================================================
 * Battle Construction & Wave Injection
 * ========================================================================= */

static void build_default_wave(ShLiveMatch *lm, ShBattle *b, int32_t round, bool is_boss_round) {
    int32_t n_enemies = 4 + round * 2;
    if (n_enemies > 24) n_enemies = 24;
    double hp_scale = 1.0 + 0.35 * (double)(round - 1);
    double atk_scale = 1.0 + 0.25 * (double)(round - 1);

    for (int32_t i = 0; i < n_enemies; i++) {
        ShSpawnEntry se;
        memset(&se, 0, sizeof(se));
        int32_t lane_r = SH_BOARD_R0 + (i % 4);
        se.time = 0.6 + (double)i * 1.1;
        se.player_idx = 0;
        se.def_id = 2000 + (i % 3);
        se.x = (double)SH_BOARD_C1;
        se.y = (double)lane_r;
        se.motion = SH_MOTION_GROUND;
        se.is_boss = false;
        se.precounted = true;
        se.block_weight = 1;
        se.lpr = 1;
        se.base.max_hp = floor(520.0 * hp_scale);
        se.base.atk = floor(95.0 * atk_scale);
        se.base.def = floor(40.0 + 15.0 * (double)(round - 1));
        se.base.res = 5.0;
        se.base.aspd = 100.0;
        se.base.bat = 1.6;
        se.base.move_speed = 0.95;
        se.base.melee_apply = true;
        se.base.rank = SH_RANK_NORMAL;
        se.profile.dmg_type = SH_DMG_PHYS;
        se.profile.max_targets = 1;
        se.profile.multi_hit = 1;
        se.profile.dmg_mul = 1.0;
        se.profile.splash_mul = 1.0;
        se.profile.elem_id = -1;
        se.route.allow_diagonal = true;
        se.route.leg_count = 1;
        se.route.legs[0].type = SH_LEG_MOVE;
        se.route.legs[0].r = SH_BOARD_R0;
        se.route.legs[0].c = SH_BOARD_C0;
        sh_battle_add_spawn(b, &se);
    }

    if (is_boss_round) {
        ShSpawnEntry boss;
        memset(&boss, 0, sizeof(boss));
        boss.time = 2.0;
        boss.player_idx = 0;
        boss.def_id = 2999;
        boss.x = (double)SH_BOARD_C1;
        boss.y = (double)(SH_BOARD_R0 + 1);
        boss.motion = SH_MOTION_GROUND;
        boss.is_boss = true;
        boss.precounted = true;
        boss.block_weight = 2;
        boss.lpr = 5;
        boss.base.max_hp = lm->shared_boss_hp > 100.0 ? lm->shared_boss_hp : 10000.0;
        boss.base.atk = floor(220.0 * atk_scale);
        boss.base.def = floor(120.0 + 20.0 * (double)round);
        boss.base.res = 15.0;
        boss.base.aspd = 100.0;
        boss.base.bat = 2.0;
        boss.base.move_speed = 0.45;
        boss.base.melee_apply = true;
        boss.base.rank = SH_RANK_BOSS;
        boss.profile.dmg_type = SH_DMG_PHYS;
        boss.profile.max_targets = 1;
        boss.profile.multi_hit = 1;
        boss.profile.dmg_mul = 1.0;
        boss.profile.splash_mul = 1.0;
        boss.profile.elem_id = -1;
        boss.route.allow_diagonal = true;
        boss.route.leg_count = 1;
        boss.route.legs[0].type = SH_LEG_MOVE;
        boss.route.legs[0].r = SH_BOARD_R0;
        boss.route.legs[0].c = SH_BOARD_C0;
        sh_battle_add_spawn(b, &boss);
    }
}

static void populate_csys_garrison_from_def(const ShGarrisonDef *gd, int32_t unit_slot,
                                            ShFullGarrisonSpec *out) {
    memset(out, 0, sizeof(*out));
    copy_str_bounded(out->garrison_id, sizeof(out->garrison_id), gd->garrison_id);
    copy_str_bounded(out->effect_key, sizeof(out->effect_key), gd->effect_key);
    out->unit_slot = unit_slot;
    out->bond_type = SH_GAR_BT_SELF;
    out->add_count = sh_data_bb_get(gd->bb, gd->bb_count, "bond_add_count",
                                    sh_data_bb_get(gd->bb, gd->bb_count, "count", 1.0));
    out->check_cnt = (int32_t)sh_data_bb_get(gd->bb, gd->bb_count, "check_cnt",
                                             sh_data_bb_get(gd->bb, gd->bb_count, "kill_count", 1.0));
    out->max_per_battle = (int32_t)sh_data_bb_get(gd->bb, gd->bb_count, "max_add_count_per_battle", 0.0);
    out->add_as_temp = sh_data_bb_get(gd->bb, gd->bb_count, "bond_add_as_tmp", 0.0) > 0.5;
    out->atk = sh_data_bb_get(gd->bb, gd->bb_count, "atk", 0.0);
    out->max_hp = sh_data_bb_get(gd->bb, gd->bb_count, "max_hp", 0.0);
    out->def = sh_data_bb_get(gd->bb, gd->bb_count, "def", 0.0);
    out->aspd = sh_data_bb_get(gd->bb, gd->bb_count, "attack_speed", 0.0);
    out->hp_regen = sh_data_bb_get(gd->bb, gd->bb_count, "hp_recovery_per_sec", 0.0);
    out->sp_recovery = sh_data_bb_get(gd->bb, gd->bb_count, "sp_recovery_per_sec", 0.0);
    out->duration = sh_data_bb_get(gd->bb, gd->bb_count, "duration", 0.0);
    out->divide_num = sh_data_bb_get(gd->bb, gd->bb_count, "divide_num", 1.0);
    if (out->divide_num <= 0.0) out->divide_num = 1.0;
    double prob = sh_data_bb_get(gd->bb, gd->bb_count, "prob", 0.0);
    if (prob > 0.0 && prob < 1.0) {
        out->has_prob = true;
        out->prob = prob;
    }
}

/* =========================================================================
 * Per-Seat Settings Resolvers (skins, loadout, ops cultivate) & Peek Notify
 * ========================================================================= */

static const char *lm_json_skip_ws(const char *p) {
    while (p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static const char *lm_json_skip_val(const char *p) {
    p = lm_json_skip_ws(p);
    if (!p || !*p) return NULL;
    if (*p == '"') {
        p++;
        while (*p) {
            if (*p == '\\' && p[1]) { p += 2; continue; }
            if (*p == '"') return p + 1;
            p++;
        }
        return NULL;
    }
    if (*p == '{' || *p == '[') {
        char open = *p, close = (open == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (*p && depth > 0) {
            if (*p == '"') {
                p = lm_json_skip_val(p);
                if (!p) return NULL;
                continue;
            }
            if (*p == open) depth++;
            else if (*p == close) depth--;
            p++;
        }
        return (depth == 0) ? p : NULL;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return p;
}

static bool lm_json_read_str_val(const char *p, char *out, size_t cap) {
    p = lm_json_skip_ws(p);
    if (!p || *p != '"') return false;
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) p++;
        if (out && cap > 0u && n + 1u < cap) out[n++] = *p;
        p++;
    }
    if (*p != '"') return false;
    if (out && cap > 0u) out[n] = '\0';
    return true;
}

static bool lm_json_read_int_val(const char *p, int32_t *out) {
    p = lm_json_skip_ws(p);
    if (!p || (!(*p >= '0' && *p <= '9') && *p != '-')) return false;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return false;
    if (out) *out = (int32_t)v;
    return true;
}

/* Finds direct child key in a JSON object starting at `{`, returning pointer to value. */
static const char *lm_json_find_in_obj(const char *obj, const char *key) {
    if (!obj || !key || !key[0]) return NULL;
    const char *p = lm_json_skip_ws(obj);
    if (!p || *p != '{') return NULL;
    p = lm_json_skip_ws(p + 1);
    size_t klen = strlen(key);
    while (p && *p && *p != '}') {
        if (*p != '"') return NULL;
        p++;
        const char *kstart = p;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) p += 2;
            else p++;
        }
        if (*p != '"') return NULL;
        size_t cur_len = (size_t)(p - kstart);
        p = lm_json_skip_ws(p + 1);
        if (*p != ':') return NULL;
        p = lm_json_skip_ws(p + 1);
        if (cur_len == klen && memcmp(kstart, key, klen) == 0) {
            return p;
        }
        p = lm_json_skip_val(p);
        if (!p) return NULL;
        p = lm_json_skip_ws(p);
        if (*p == ',') p = lm_json_skip_ws(p + 1);
    }
    return NULL;
}

static bool lm_seat_skin_for(const ShLiveMatch *lm, int32_t seat, const char *char_id,
                             char *out_skin, size_t cap) {
    if (!lm || !seat_valid(lm, seat) || !char_id || !char_id[0]) return false;
    const char *json = lm->seat_skins_json[seat];
    if (!json || !json[0]) return false;
    const char *val = lm_json_find_in_obj(json, char_id);
    if (!val) {
        const char *choices = lm_json_find_in_obj(json, "choices");
        if (choices && *choices == '{') val = lm_json_find_in_obj(choices, char_id);
    }
    if (!val) return false;
    return lm_json_read_str_val(val, out_skin, cap) && out_skin[0] != '\0';
}

static bool lm_seat_loadout_for(const ShLiveMatch *lm, int32_t seat,
                                const char *chess_id, const char *char_id,
                                int8_t *out_skill_idx, char *out_equip, size_t equip_cap) {
    if (out_equip && equip_cap > 0u) out_equip[0] = '\0';
    if (!lm || !seat_valid(lm, seat)) return false;
    const char *json = lm->seat_loadout_json[seat];
    if (!json || !json[0]) return false;
    const char *root = json;
    const char *entries = lm_json_find_in_obj(json, "entries");
    if (entries && *entries == '{') root = entries;
    const char *entry = NULL;
    if (chess_id && chess_id[0]) entry = lm_json_find_in_obj(root, chess_id);
    if (!entry && char_id && char_id[0]) entry = lm_json_find_in_obj(root, char_id);
    if (!entry || *entry != '{') return false;
    bool found = false;
    const char *sval = lm_json_find_in_obj(entry, "skillIndex");
    int32_t si = -1;
    if (sval && lm_json_read_int_val(sval, &si) && si >= 0 && si <= 10) {
        if (out_skill_idx) *out_skill_idx = (int8_t)si;
        found = true;
    }
    const char *mval = lm_json_find_in_obj(entry, "uniEquipId");
    if (mval && out_equip && equip_cap > 0u && lm_json_read_str_val(mval, out_equip, equip_cap) && out_equip[0]) {
        found = true;
    }
    return found;
}

static int32_t lm_seat_potential_for(const ShLiveMatch *lm, int32_t seat, const char *char_id) {
    if (lm && seat_valid(lm, seat) && char_id && char_id[0] &&
        lm->seat_ops_json[seat] && lm->seat_ops_json[seat][0]) {
        const char *entry = lm_json_find_in_obj(lm->seat_ops_json[seat], char_id);
        if (entry && *entry == '{') {
            const char *pval = lm_json_find_in_obj(entry, "potential");
            int32_t pot = 6;
            if (pval && lm_json_read_int_val(pval, &pot) && pot >= 1 && pot <= 6) {
                return pot;
            }
        }
    }
    return 6;
}

static void lm_parse_seat_not_owned(ShLiveMatch *lm, int32_t seat);
static void lm_resolve_seat_diy(ShLiveMatch *lm, int32_t seat, bool reset_picks);
static void lm_inject_diy_into_shop(ShLiveMatch *lm, int32_t seat);
static int32_t lm_diy_stock_idx_for_chess(const ShLiveMatch *lm, int32_t seat, int32_t chess_idx);

static void lm_seat_cult_mul(const ShLiveMatch *lm, int32_t seat, const char *char_id,
                             double *out_atk, double *out_def, double *out_hp) {
    /* Default official cultivation: E2 Lv.60 (cultivate=3 -> 1.1x ATK/DEF/HP) */
    double atk = 1.1, def = 1.1, hp = 1.1;
    if (lm && seat_valid(lm, seat) && char_id && char_id[0] &&
        lm->seat_ops_json[seat] && lm->seat_ops_json[seat][0]) {
        const char *entry = lm_json_find_in_obj(lm->seat_ops_json[seat], char_id);
        if (entry && *entry == '{') {
            const char *cval = lm_json_find_in_obj(entry, "cultivate");
            int32_t cult = 3;
            if (cval && lm_json_read_int_val(cval, &cult)) {
                if (cult <= 0)      { atk = 1.0;  def = 1.0;  hp = 1.0;  }
                else if (cult == 1) { atk = 1.05; def = 1.05; hp = 1.0;  }
                else if (cult == 2) { atk = 1.1;  def = 1.05; hp = 1.05; }
                else                { atk = 1.1;  def = 1.1;  hp = 1.1;  }
            }
        }
    }
    if (out_atk) *out_atk = atk;
    if (out_def) *out_def = def;
    if (out_hp)  *out_hp  = hp;
}

static void lm_parse_seat_not_owned(ShLiveMatch *lm, int32_t seat) {
    if (!lm || !lm->rules_rt || !seat_valid(lm, seat)) return;
    ShStandInResolver *sr = &lm->rules_rt->seats[seat].standin;
    memset(sr, 0, sizeof(*sr));
    const char *json = lm->seat_not_owned_json[seat];
    if (!json || json[0] != '[') return;
    const char *p = json + 1;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
        if (*p == ']' || *p == '\0') break;
        if (*p != '"') { p++; continue; }
        p++;
        char id[SH_RULES_ID_MAX];
        size_t n = 0u;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) p++;
            if (n + 1u < sizeof(id)) id[n++] = *p;
            p++;
        }
        id[n] = '\0';
        if (*p == '"') p++;
        if (n > 0u) sh_standin_mark_dropped(sr, id);
    }
}

static int32_t lm_diy_tier_of_slot_key(const ShLiveMatch *lm, const char *slot_key) {
    if (!slot_key || !slot_key[0]) return 0;
    if (lm && lm->rules_catalog) {
        for (int32_t i = 0; i < lm->rules_catalog->diy.slot_count; i++) {
            if (strcmp(lm->rules_catalog->diy.slots[i].base_id, slot_key) == 0) {
                return lm->rules_catalog->diy.slots[i].tier;
            }
        }
    }
    if (strstr(slot_key, "_5_") || strstr(slot_key, "diyBench_5")) return 5;
    if (strstr(slot_key, "_6_") || strstr(slot_key, "diyBench_6")) return 6;
    return 0;
}

static void lm_parse_seat_diy_preset(const ShLiveMatch *lm, int32_t seat, ShDiyLoadout *out) {
    memset(out, 0, sizeof(*out));
    if (!lm || !seat_valid(lm, seat)) return;
    const char *json = lm->seat_diy_json[seat];
    if (!json || json[0] != '{') return;

    const char *p = json + 1;
    int32_t depth = 1;
    while (*p && depth > 0) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
        if (*p == '}' || *p == '\0') break;
        if (*p != '"') { p++; continue; }
        p++;
        char key[SH_RULES_ID_MAX];
        size_t kn = 0u;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) p++;
            if (kn + 1u < sizeof(key)) key[kn++] = *p;
            p++;
        }
        key[kn] = '\0';
        if (*p == '"') p++;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (*p != ':') continue;
        p++;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (*p == '{') {
            const char *obj_start = p;
            int32_t od = 0;
            bool in_str = false;
            while (*p) {
                if (*p == '"' && (p == obj_start || p[-1] != '\\')) in_str = !in_str;
                else if (!in_str) {
                    if (*p == '{') od++;
                    else if (*p == '}') { od--; p++; if (od == 0) break; continue; }
                }
                p++;
            }
            if (kn > 0u && out->pick_count < SH_DIY_MAX_PICKS) {
                const char *cid_v = lm_json_find_in_obj(obj_start, "charId");
                char cid[SH_RULES_ID_MAX] = {0};
                if (cid_v && lm_json_read_str_val(cid_v, cid, sizeof(cid)) && cid[0]) {
                    ShDiyPick *pk = &out->picks[out->pick_count++];
                    memset(pk, 0, sizeof(*pk));
                    copy_str_bounded(pk->slot_key, sizeof(pk->slot_key), key);
                    copy_str_bounded(pk->char_id, sizeof(pk->char_id), cid);
                    pk->skill_index = -1;
                    const char *sv = lm_json_find_in_obj(obj_start, "skillIndex");
                    int32_t si = -1;
                    if (sv && lm_json_read_int_val(sv, &si)) pk->skill_index = si;
                    const char *mv = lm_json_find_in_obj(obj_start, "uniEquipId");
                    if (mv) (void)lm_json_read_str_val(mv, pk->uni_equip_id, sizeof(pk->uni_equip_id));
                }
            }
        } else {
            /* Skip scalar/array value */
            int32_t ad = 0;
            bool in_str = false;
            while (*p) {
                if (*p == '"' && p[-1] != '\\') in_str = !in_str;
                else if (!in_str) {
                    if (*p == '[' || *p == '{') ad++;
                    else if (*p == ']' || *p == '}') {
                        if (ad == 0) break;
                        ad--;
                    } else if (*p == ',' && ad == 0) break;
                }
                p++;
            }
        }
    }
}

static bool lm_diy_char_off_status(const ShLiveMatch *lm, const char *char_id,
                                   char banned_bonds[4][32], int32_t *out_banned_cnt) {
    if (out_banned_cnt) *out_banned_cnt = 0;
    if (!lm || !lm->rules_catalog || !char_id || !char_id[0]) return false;
    uint32_t off_mask = lm->drawn_disabled_bond_mask | lm->static_disabled_bond_mask;
    const ShDiyCatalog *dc = &lm->rules_catalog->diy;
    for (int32_t i = 0; i < dc->operator_count; i++) {
        if (strcmp(dc->operators[i].char_id, char_id) != 0) continue;
        const ShDiyOperatorDef *op = &dc->operators[i];
        if (op->bond_count <= 0) return false;
        int32_t bcnt = 0;
        for (int32_t bi = 0; bi < op->bond_count && bi < 4; bi++) {
            int32_t rbi = sh_rules_find_bond(lm->rules_catalog, op->bond_ids[bi]);
            if (rbi >= 0 && rbi < 32 && (off_mask & (UINT32_C(1) << (uint32_t)rbi)) != 0u) {
                if (banned_bonds && bcnt < 4) {
                    copy_str_bounded(banned_bonds[bcnt], 32u, op->bond_ids[bi]);
                }
                bcnt++;
            }
        }
        if (out_banned_cnt) *out_banned_cnt = bcnt;
        return (bcnt == op->bond_count);
    }
    return false;
}

static void lm_resolve_seat_diy(ShLiveMatch *lm, int32_t seat, bool reset_picks) {
    if (!lm || !seat_valid(lm, seat)) return;
    ShLiveSeat *ls = &lm->seats[seat];
    if (reset_picks) {
        ls->diy_picked_t5 = false;
        ls->diy_picked_t6 = false;
        ls->diy_chosen_t5_cnt = 0;
        ls->diy_chosen_t6_cnt = 0;
    }
    ls->diy_active_count = 0;
    if (lm->rules_rt) {
        memset(&lm->rules_rt->seats[seat].diy, 0, sizeof(lm->rules_rt->seats[seat].diy));
    }

    ShDiyLoadout preset;
    lm_parse_seat_diy_preset(lm, seat, &preset);
    if (preset.pick_count <= 0) return;

    /* For each tier (5 and 6), collect ordered candidates: slotted first, then diyBench_* */
    for (int32_t tier = 5; tier <= 6; tier++) {
        const ShDiyPick *cands[12];
        bool is_bench[12];
        int32_t nc = 0;
        /* Collect default slot IDs for this tier */
        char slot_ids[6][SH_LIVE_ID_MAX];
        int32_t slot_shop_lvls[6];
        int32_t nslots = 0;
        if (lm->rules_catalog) {
            for (int32_t si = 0; si < lm->rules_catalog->diy.slot_count && nslots < 6; si++) {
                if (lm->rules_catalog->diy.slots[si].tier == tier) {
                    copy_str_bounded(slot_ids[nslots], SH_LIVE_ID_MAX, lm->rules_catalog->diy.slots[si].base_id);
                    slot_shop_lvls[nslots] = lm->rules_catalog->diy.slots[si].shop_level > 0
                                                 ? lm->rules_catalog->diy.slots[si].shop_level : tier;
                    nslots++;
                }
            }
        }
        if (nslots == 0) {
            snprintf(slot_ids[0], SH_LIVE_ID_MAX, "chess_char_%d_diy1_a", tier);
            snprintf(slot_ids[1], SH_LIVE_ID_MAX, "chess_char_%d_diy2_a", tier);
            slot_shop_lvls[0] = tier;
            slot_shop_lvls[1] = tier;
            nslots = 2;
        }
        /* First pass: slotted picks */
        for (int32_t i = 0; i < preset.pick_count && nc < 12; i++) {
            if (lm_diy_tier_of_slot_key(lm, preset.picks[i].slot_key) != tier) continue;
            if (strncmp(preset.picks[i].slot_key, "diyBench_", 9) == 0) continue;
            cands[nc] = &preset.picks[i];
            is_bench[nc] = false;
            nc++;
        }
        /* Second pass: bench picks */
        for (int32_t i = 0; i < preset.pick_count && nc < 12; i++) {
            if (lm_diy_tier_of_slot_key(lm, preset.picks[i].slot_key) != tier) continue;
            if (strncmp(preset.picks[i].slot_key, "diyBench_", 9) != 0) continue;
            cands[nc] = &preset.picks[i];
            is_bench[nc] = true;
            nc++;
        }
        if (nc == 0) continue;

        int32_t want = nc < nslots ? nc : nslots;
        char (*chosen_arr)[SH_LIVE_ID_MAX] = (tier == 5) ? ls->diy_chosen_t5 : ls->diy_chosen_t6;
        int32_t *chosen_cnt = (tier == 5) ? &ls->diy_chosen_t5_cnt : &ls->diy_chosen_t6_cnt;
        bool picked = (tier == 5) ? ls->diy_picked_t5 : ls->diy_picked_t6;

        /* Map chosen candidates to active slots: keep slotted chosen in original slot, fill freed slots with bench */
        bool slot_used[6] = { false, false, false, false, false, false };
        const ShDiyPick *slot_pick[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
        bool cand_placed[12] = { false };

        if (nslots > 2) {
            /* 12-slot seasons (diyBring): all up-to-6 slotted + promoted bench candidates occupy slots 1..6 */
            for (int32_t ci = 0; ci < nc; ci++) {
                if (is_bench[ci]) continue;
                for (int32_t si = 0; si < nslots; si++) {
                    if (!slot_used[si] && strcmp(slot_ids[si], cands[ci]->slot_key) == 0) {
                        slot_used[si] = true;
                        slot_pick[si] = cands[ci];
                        cand_placed[ci] = true;
                        break;
                    }
                }
            }
            for (int32_t ci = 0; ci < nc; ci++) {
                if (cand_placed[ci]) continue;
                for (int32_t si = 0; si < nslots; si++) {
                    if (!slot_used[si]) {
                        slot_used[si] = true;
                        slot_pick[si] = cands[ci];
                        cand_placed[ci] = true;
                        break;
                    }
                }
            }
        } else {
            if (!picked || *chosen_cnt != want) {
                *chosen_cnt = 0;
                for (int32_t pass = 0; pass < 2 && *chosen_cnt < want; pass++) {
                    for (int32_t ci = 0; ci < nc && *chosen_cnt < want; ci++) {
                        bool is_off = lm_diy_char_off_status(lm, cands[ci]->char_id, NULL, NULL);
                        if ((pass == 0 && is_off) || (pass == 1 && !is_off)) continue;
                        copy_str_bounded(chosen_arr[(*chosen_cnt)++], SH_LIVE_ID_MAX, cands[ci]->char_id);
                    }
                }
            }
            for (int32_t ch = 0; ch < *chosen_cnt; ch++) {
                for (int32_t ci = 0; ci < nc; ci++) {
                    if (cand_placed[ci] || is_bench[ci]) continue;
                    if (strcmp(cands[ci]->char_id, chosen_arr[ch]) == 0) {
                        for (int32_t si = 0; si < nslots; si++) {
                            if (!slot_used[si] && strcmp(slot_ids[si], cands[ci]->slot_key) == 0) {
                                slot_used[si] = true;
                                slot_pick[si] = cands[ci];
                                cand_placed[ci] = true;
                                break;
                            }
                        }
                        break;
                    }
                }
            }
            for (int32_t ch = 0; ch < *chosen_cnt; ch++) {
                for (int32_t ci = 0; ci < nc; ci++) {
                    if (cand_placed[ci]) continue;
                    if (strcmp(cands[ci]->char_id, chosen_arr[ch]) == 0) {
                        for (int32_t si = 0; si < nslots; si++) {
                            if (!slot_used[si]) {
                                slot_used[si] = true;
                                slot_pick[si] = cands[ci];
                                cand_placed[ci] = true;
                                break;
                            }
                        }
                        break;
                    }
                }
            }
        }

        int32_t coop_mul = (lm->match.num_players >= 2) ? 2 : 1;
        int32_t base_cap = (tier == 5) ? 8 : 5;
        for (int32_t si = 0; si < nslots && ls->diy_active_count < 12; si++) {
            if (!slot_pick[si]) continue;
            int32_t ai = ls->diy_active_count++;
            copy_str_bounded(ls->diy_active_slot[ai], SH_LIVE_ID_MAX, slot_ids[si]);
            copy_str_bounded(ls->diy_active_char[ai], SH_LIVE_ID_MAX, slot_pick[si]->char_id);
            ls->diy_active_skill[ai] = slot_pick[si]->skill_index;
            copy_str_bounded(ls->diy_active_equip[ai], SH_LIVE_ID_MAX, slot_pick[si]->uni_equip_id);
            ls->diy_active_tier[ai] = tier;
            ls->diy_active_shop_lvl[ai] = slot_shop_lvls[si];
            ls->diy_active_banned[ai] = lm_diy_char_off_status(lm, slot_pick[si]->char_id, NULL, NULL);
            bool allowed_by_bring = true;
            if (lm->cfg.has_diy_bring) {
                if (!ls->diy_bring_confirmed) {
                    allowed_by_bring = false;
                } else {
                    allowed_by_bring = false;
                    for (int32_t bi = 0; bi < ls->diy_bring_slot_count; bi++) {
                        if (strcmp(ls->diy_bring_slots[bi], slot_ids[si]) == 0) {
                            allowed_by_bring = true;
                            break;
                        }
                    }
                }
            }
            ls->diy_stock_cap[ai] = (!ls->diy_active_banned[ai] && allowed_by_bring) ? (base_cap * coop_mul) : 0;
            ls->diy_stock_left[ai] = ls->diy_stock_cap[ai];
            if (lm->rules_rt && lm->rules_rt->seats[seat].diy.pick_count < SH_DIY_MAX_PICKS) {
                ShDiyPick *dp = &lm->rules_rt->seats[seat].diy.picks[lm->rules_rt->seats[seat].diy.pick_count++];
                memset(dp, 0, sizeof(*dp));
                copy_str_bounded(dp->slot_key, sizeof(dp->slot_key), slot_ids[si]);
                copy_str_bounded(dp->char_id, sizeof(dp->char_id), slot_pick[si]->char_id);
                dp->skill_index = slot_pick[si]->skill_index;
                copy_str_bounded(dp->uni_equip_id, sizeof(dp->uni_equip_id), slot_pick[si]->uni_equip_id);
            }
        }
    }
}

static int32_t lm_diy_stock_idx_for_chess(const ShLiveMatch *lm, int32_t seat, int32_t chess_idx) {
    if (!lm || !seat_valid(lm, seat) || chess_idx < 0) return -1;
    const ShLiveSeat *ls = &lm->seats[seat];
    if (ls->diy_active_count <= 0) return -1;
    char ctmp[32];
    const char *cid_s = resolve_chess_id_str(lm, chess_idx, ctmp);
    if (!cid_s || !cid_s[0]) return -1;
    for (int32_t i = 0; i < ls->diy_active_count; i++) {
        if (strcmp(ls->diy_active_slot[i], cid_s) == 0) return i;
    }
    return -1;
}

static void lm_inject_diy_into_shop(ShLiveMatch *lm, int32_t seat) {
    if (!lm || !seat_valid(lm, seat) || !lm->match.catalog) return;
    ShLiveSeat *ls = &lm->seats[seat];
    if (ls->diy_active_count <= 0) return;
    ShMatchPlayer *p = &lm->match.players[seat];
    const ShMatchCatalog *cat = lm->match.catalog;
    ShSharedPool *sp = sh_match_pool_for(&lm->match, seat);

    for (int32_t sl = 0; sl < SH_MATCH_SHOP_SLOTS; sl++) {
        if (p->shop[sl].kind != SH_SLOT_CHESS || p->shop[sl].bought || p->shop[sl].locked) continue;
        int16_t cur_ci = p->shop[sl].chess_idx;
        if (cur_ci < 0 || cur_ci >= cat->num_chess) continue;
        int32_t slot_tier = (int32_t)cat->chess[cur_ci].tier;
        if (slot_tier != 5 && slot_tier != 6) continue;

        /* Compute total shared copies in this tier + eligible private DIY copies */
        int32_t diy_total = 0;
        int32_t diy_cands[12];
        int32_t diy_cidx[12];
        int32_t ndiy = 0;
        for (int32_t k = 0; k < ls->diy_active_count; k++) {
            if (ls->diy_active_banned[k] || ls->diy_stock_left[k] <= 0) continue;
            if (ls->diy_active_tier[k] != slot_tier) continue;
            if (p->level < ls->diy_active_shop_lvl[k]) continue;
            int32_t cat_ci = -1;
            for (int32_t ci = 0; ci < cat->num_chess; ci++) {
                char ctmp[32];
                if (strcmp(resolve_chess_id_str(lm, ci, ctmp), ls->diy_active_slot[k]) == 0) {
                    cat_ci = ci;
                    break;
                }
            }
            if (cat_ci < 0) continue;
            diy_cands[ndiy] = k;
            diy_cidx[ndiy] = cat_ci;
            diy_total += ls->diy_stock_left[k];
            ndiy++;
        }
        if (ndiy == 0 || diy_total <= 0) continue;
        int32_t shared_total = 0;
        if (sp) {
            for (int32_t ci = 0; ci < cat->num_chess && ci < sp->num_chess; ci++) {
                if ((int32_t)cat->chess[ci].tier == slot_tier && sh_pool_has(sp, ci)) {
                    shared_total += sh_pool_left(sp, ci);
                }
            }
        }
        int32_t roll = sh_rng_int(&lm->match.rng_shop, shared_total + diy_total);
        if (roll < diy_total) {
            int32_t acc = 0;
            for (int32_t j = 0; j < ndiy; j++) {
                acc += ls->diy_stock_left[diy_cands[j]];
                if (roll < acc) {
                    p->shop[sl].chess_idx = (int16_t)diy_cidx[j];
                    p->shop[sl].price = cat->chess[diy_cidx[j]].price > 0 ? cat->chess[diy_cidx[j]].price : slot_tier;
                    break;
                }
            }
        }
    }
}

static void spawn_player_board_into_battle_ex(ShLiveMatch *lm, int32_t seat, ShBattle *b,
                                              ShKitRuntime *kit_rt, ShCombatSystemsSpec *cspec,
                                              int32_t owner_slot, char boss_side) {
    const ShMatchPlayer *p = &lm->match.players[seat];
    const ShMatchCatalog *cat = lm->match.catalog;

    /* Aggregate active SP_DRAFT tactic ally combat modifiers */
    double tactic_atk_pct = 0.0;
    double tactic_def_pct = 0.0;
    double tactic_hp_pct = 0.0;
    double tactic_respawn_mul = 1.0;
    if (lm->rules_rt && seat >= 0 && seat < SH_MAX_PLAYER_CAPACITY) {
        const ShRulesSeatState *rst = &lm->rules_rt->seats[seat];
        for (int32_t ei = 0; ei < rst->effect_count; ei++) {
            const ShRuleEffectRef *ef = &rst->effects[ei];
            if (!ef->battle) continue;
            tactic_atk_pct += ef->ally_atk_pct;
            tactic_def_pct += ef->ally_def_pct;
            tactic_hp_pct  += ef->ally_hp_pct;
            if (ef->ally_respawn_mul > 0.0 && ef->ally_respawn_mul != 1.0) {
                tactic_respawn_mul *= ef->ally_respawn_mul;
            }
        }
    }

    int32_t active_bonds = __builtin_popcount(p->bond_active_mask);
    /* Only apply synthetic bond/item fallback multipliers when real ShDataStore is absent */
    bool use_synth_scale = (lm->data_store == NULL);
    double bond_mul = use_synth_scale ? (1.0 + 0.08 * (double)active_bonds) : 1.0;

    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        const ShMatchUnit *mu = &p->board[i];
        if (!mu->active || mu->kind != SH_PIECE_CHESS) continue;

        int32_t cid = mu->chess_idx;
        if (cid < 0 || cid >= cat->num_chess) continue;
        const ShChessDef *cdef = &cat->chess[cid];

        double star_hp_mul  = (mu->star >= 3) ? 3.0 : ((mu->star == 2) ? 1.8 : 1.0);
        double star_atk_mul = (mu->star >= 3) ? 2.2 : ((mu->star == 2) ? 1.5 : 1.0);
        double star_def_mul = 1.0 + 0.10 * (double)(mu->star > 0 ? mu->star - 1 : 0);

        double item_atk_mul = use_synth_scale ? (1.0 + 0.15 * (double)mu->item_count) : 1.0;
        double item_hp_flat = use_synth_scale ? (250.0 * (double)mu->item_count) : 0.0;

        ShUnitBase base;
        ShAttackProfile prof;
        ShSkill skill;
        const int32_t *rel_rc = NULL;
        int32_t rel_cnt = 0;
        int32_t def_id = cid + 1;
        bool ground = (cdef->position != 1u);

        char cid_tmp[32];
        const char *chess_id_str = resolve_chess_id_str(lm, cid, cid_tmp);
        const ShDataChessDef *dch = NULL;
        if (lm->data_store && chess_id_str) {
            int32_t dci = sh_data_find_chess(lm->data_store, chess_id_str);
            if (dci >= 0) {
                dch = &lm->data_store->chess[dci];
                /* Use official golden/elite chess stats when promoted (star >= 2) */
                if (mu->star >= 2 && dch->golden_id[0] != '\0') {
                    int32_t gci = sh_data_find_chess(lm->data_store, dch->golden_id);
                    if (gci >= 0) {
                        dch = &lm->data_store->chess[gci];
                        star_hp_mul = 1.0;
                        star_atk_mul = 1.0;
                        star_def_mul = 1.0;
                    }
                }
            }
        }

        const ShUnitDefEntry *gd_e = resolve_chess_def(lm, cid);
        if (dch) {
            base = dch->base;
            prof = dch->profile;
            skill = dch->skill;
            rel_rc = dch->rel_range_count > 0 ? dch->rel_range_rc
                                              : (dch->position_ground ? SH_DEFAULT_MELEE_RANGE : SH_DEFAULT_RANGED_RANGE);
            rel_cnt = dch->rel_range_count > 0 ? dch->rel_range_count : (dch->position_ground ? 2 : 8);
            def_id = gd_e ? gd_e->def_id : (cid + 1);
            if (mu->star >= 2 && lm->gd && dch->chess_id[0] != '\0') {
                int32_t g_did = sh_gd_find_unit(lm->gd, dch->chess_id);
                if (g_did >= 0) def_id = g_did;
            }
            ground = dch->position_ground;
        } else if (gd_e) {
            base = gd_e->base;
            prof = gd_e->profile;
            skill = gd_e->skill;
            rel_rc = gd_e->rel_range_rc;
            rel_cnt = gd_e->rel_range_count;
            def_id = gd_e->def_id;
            ground = !gd_e->profile.ranged;
        } else {
            memset(&base, 0, sizeof(base));
            memset(&prof, 0, sizeof(prof));
            memset(&skill, 0, sizeof(skill));
            int32_t tier = cdef->tier > 0 ? (int32_t)cdef->tier : 1;
            bool ranged = (cdef->position == 1u);
            ground = !ranged;
            base.max_hp = ranged ? (1200.0 + 260.0 * tier) : (2100.0 + 420.0 * tier);
            base.atk = ranged ? (340.0 + 95.0 * tier) : (280.0 + 80.0 * tier);
            base.def = ranged ? (90.0 + 20.0 * tier) : (240.0 + 60.0 * tier);
            base.res = ranged ? 15.0 : 5.0;
            base.aspd = 100.0;
            base.bat = ranged ? 1.2 : 1.0;
            base.block_cnt = ranged ? 1.0 : (tier >= 4 ? 3.0 : 2.0);
            base.sp_recovery = 1.0;
            base.cost = 10.0 + 2.0 * tier;
            base.respawn_time = 15.0;

            prof.dmg_type = ranged ? SH_DMG_ARTS : SH_DMG_PHYS;
            prof.ranged = ranged;
            prof.can_hit_fly = ranged;
            prof.max_targets = 1;
            prof.multi_hit = 1;
            prof.dmg_mul = 1.0;
            prof.splash_mul = 1.0;
            prof.elem_id = -1;

            skill.enabled = true;
            skill.auto_cast = true;
            skill.sp_type = 0;
            skill.sp_cost = 12.0;
            skill.init_sp = 6.0;
            skill.duration = 5.0;
            skill.atk_pct_bonus = 0.45;
            skill.dmg_type_override = -1;

            rel_rc = ranged ? SH_DEFAULT_RANGED_RANGE : SH_DEFAULT_MELEE_RANGE;
            rel_cnt = ranged ? 8 : 2;
        }

        /* Resolve DIY or Stand-in substitution if configured on this seat */
        ShResolvedUnitRecord resolved_rec;
        bool has_override_rec = false;
        if (lm->rules_rt && lm->rules_catalog && chess_id_str && chess_id_str[0] != '\0') {
            const ShRulesSeatState *rst = &lm->rules_rt->seats[seat];
            const char *lookup_id = (dch && dch->chess_id[0]) ? dch->chess_id : chess_id_str;
            const char *base_key = (dch && dch->base_id[0]) ? dch->base_id : chess_id_str;
            if (dch && dch->is_diy && rst->diy.pick_count > 0) {
                for (int32_t pi = 0; pi < rst->diy.pick_count; pi++) {
                    if (strcmp(rst->diy.picks[pi].slot_key, base_key) == 0 ||
                        strcmp(rst->diy.picks[pi].slot_key, chess_id_str) == 0) {
                        if (sh_diy_compose_record(lm->rules_catalog, base_key,
                                                  &rst->diy.picks[pi], mu->star >= 2, &resolved_rec)) {
                            has_override_rec = true;
                        }
                        break;
                    }
                }
            }
            if (!has_override_rec && rst->standin.dropped_count > 0) {
                if (sh_standin_resolve(lm->rules_catalog, &rst->standin, lookup_id, &resolved_rec) &&
                    resolved_rec.is_stand_in) {
                    has_override_rec = true;
                }
            }
        }
        if (has_override_rec) {
            if (resolved_rec.stats.max_hp > 0.0) base.max_hp = resolved_rec.stats.max_hp;
            if (resolved_rec.stats.atk > 0.0)    base.atk = resolved_rec.stats.atk;
            if (resolved_rec.stats.def >= 0.0)   base.def = resolved_rec.stats.def;
            if (resolved_rec.stats.res >= 0.0)   base.res = resolved_rec.stats.res;
            if (resolved_rec.stats.bat > 0.0)    base.bat = resolved_rec.stats.bat;
            if (resolved_rec.stats.aspd > 0.0)   base.aspd = resolved_rec.stats.aspd;
            if (resolved_rec.stats.block_cnt >= 0) base.block_cnt = (double)resolved_rec.stats.block_cnt;
            if (resolved_rec.stats.respawn_time > 0.0) base.respawn_time = resolved_rec.stats.respawn_time;
            if (resolved_rec.stats.sp_recovery > 0.0)  base.sp_recovery = resolved_rec.stats.sp_recovery;
            ground = (strcmp(resolved_rec.position, "RANGED") != 0);
            prof.ranged = !ground;
            prof.can_hit_fly = prof.can_hit_fly || !ground;
            if (!ground && rel_cnt <= 2) {
                rel_rc = SH_DEFAULT_RANGED_RANGE;
                rel_cnt = 8;
            }
            star_hp_mul = 1.0;
            star_atk_mul = 1.0;
            star_def_mul = 1.0;
        }

        /* Official cultivation (shared/potential.js cultivate 0..3; default E2 Lv.60 = 1.1x ATK/DEF/HP) */
        if (lm->data_store != NULL &&
            !(has_override_rec && (resolved_rec.is_stand_in || resolved_rec.is_diy_proto))) {
            const char *c_char = has_override_rec ? resolved_rec.char_id
                                                  : (dch ? dch->char_id : NULL);
            double cm_atk = 1.1, cm_def = 1.1, cm_hp = 1.1;
            lm_seat_cult_mul(lm, seat, c_char, &cm_atk, &cm_def, &cm_hp);
            base.max_hp *= cm_hp;
            base.atk    *= cm_atk;
            base.def    *= cm_def;
        }

        base.max_hp = floor(base.max_hp * star_hp_mul * bond_mul * (1.0 + tactic_hp_pct) + item_hp_flat);
        base.atk = floor(base.atk * star_atk_mul * bond_mul * item_atk_mul * (1.0 + tactic_atk_pct));
        base.def = floor(base.def * star_def_mul * (1.0 + tactic_def_pct));
        if (base.respawn_time > 0.0 && tactic_respawn_mul != 1.0) {
            base.respawn_time *= tactic_respawn_mul;
        }

        int32_t dep_r = mu->r;
        int32_t dep_c = mu->c;
        uint8_t dep_dir = mu->dir;
        bool is_boss_field = (lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active;
        if (lm->data_store != NULL && is_boss_field && boss_side != '\0') {
            ShBossPlacement bp = sh_boss_field_placement(boss_side, mu->r, mu->c, mu->dir);
            dep_r = bp.row;
            dep_c = bp.col;
            dep_dir = bp.dir;
        } else if (boss_side == 'U') {
            /* UNITE (联防) helper offset: colOffset = owner_slot * 4 clamped into 11x11 */
            if (owner_slot > 0 && dep_c + 4 <= 10) dep_c += 4;
        }

        int32_t slot = sh_battle_add_ally(b, owner_slot, SH_KIND_OP,
                                          dep_r, dep_c, (ShDir)dep_dir, ground,
                                          &base, &prof,
                                          skill.enabled ? &skill : NULL,
                                          rel_rc, rel_cnt);
        if (slot < 0) continue;
        b->units[slot].def_id = def_id;
        b->units[slot].match_uid = mu->uid;
        int8_t eff_skill_idx = has_override_rec
                                   ? (int8_t)resolved_rec.skill_index
                                   : (dch ? dch->skill_index : (int8_t)-1);
        char lo_equip_id[48] = {0};
        if (!has_override_rec && dch) {
            lm_seat_loadout_for(lm, seat, dch->chess_id, dch->char_id,
                                &eff_skill_idx, lo_equip_id, sizeof(lo_equip_id));
        }
        b->units[slot].skill_index = eff_skill_idx;
        b->units[slot].proj_vis = 0u;
        if (dch && dch->projectile[0] != '\0') {
            const char *ps = dch->projectile;
            if (strcmp(ps, "arrow") == 0)          b->units[slot].proj_vis = SH_ATK_VIS_ARROW;
            else if (strcmp(ps, "bolt") == 0)      b->units[slot].proj_vis = SH_ATK_VIS_BOLT;
            else if (strcmp(ps, "orb") == 0)       b->units[slot].proj_vis = SH_ATK_VIS_ORB;
            else if (strcmp(ps, "beam") == 0)      b->units[slot].proj_vis = SH_ATK_VIS_BEAM;
            else if (strcmp(ps, "bomb") == 0)      b->units[slot].proj_vis = SH_ATK_VIS_BOMB;
            else if (strcmp(ps, "lob") == 0)       b->units[slot].proj_vis = SH_ATK_VIS_LOB;
            else if (strcmp(ps, "drone") == 0)     b->units[slot].proj_vis = SH_ATK_VIS_DRONE;
            else if (strcmp(ps, "boomerang") == 0) b->units[slot].proj_vis = SH_ATK_VIS_BOOMERANG;
            else if (strcmp(ps, "droneBomb") == 0) b->units[slot].proj_vis = SH_ATK_VIS_DRONE_BOMB;
            else if (strcmp(ps, "chain") == 0)     b->units[slot].proj_vis = SH_ATK_VIS_CHAIN;
            else if (strcmp(ps, "chainHeal") == 0) b->units[slot].proj_vis = SH_ATK_VIS_CHAIN_HEAL;
        }

        /* Attach full 1:1 Operator Kit (277 registered kits + automatic genericKit fallback) */
        if (kit_rt) {
            const char *char_id_s = has_override_rec && resolved_rec.char_id[0]
                                        ? resolved_rec.char_id
                                        : ((dch && dch->char_id[0]) ? dch->char_id : NULL);
            const char *kit_chess_id = has_override_rec ? NULL
                                                        : ((dch && dch->chess_id[0]) ? dch->chess_id : chess_id_str);
            ShSubProf subprof = (dch && dch->sub_profession[0])
                                    ? sh_subprof_from_name(dch->sub_profession)
                                    : SH_SUBPROF_NONE;

            ShBlackboard skill_bb;
            sh_bb_init(&skill_bb);
            if (dch) {
                for (int32_t bi = 0; bi < dch->bb_count && bi < SH_MAX_BB_ENTRIES; bi++) {
                    sh_bb_set(&skill_bb, dch->bb[bi].key, dch->bb[bi].val);
                }
            }
            if (skill.enabled) {
                double dummy = 0.0;
                if (!sh_bb_get(&skill_bb, "sp_cost", &dummy) && skill.sp_cost > 0.0) {
                    sh_bb_set(&skill_bb, "sp_cost", skill.sp_cost);
                }
                if (!sh_bb_get(&skill_bb, "init_sp", &dummy)) {
                    sh_bb_set(&skill_bb, "init_sp", skill.init_sp);
                }
                if (!sh_bb_get(&skill_bb, "duration", &dummy) && skill.duration > 0.0) {
                    sh_bb_set(&skill_bb, "duration", skill.duration);
                }
            }

            const ShOpKitEntry *kentry = sh_opkit_find(lm->opkit_registry, char_id_s, kit_chess_id);
            if (kentry || dch) {
                ShGenericSkillMeta gmeta;
                sh_generic_meta_init(&gmeta);
                if (skill.enabled) {
                    gmeta.sp_cost = skill.sp_cost;
                    gmeta.init_sp = skill.init_sp;
                    gmeta.duration = skill.duration;
                }
                int32_t kit_skill_idx = has_override_rec ? resolved_rec.skill_index
                                                         : (eff_skill_idx >= 0 ? (int32_t)eff_skill_idx : -1);
                const char *kit_mod_id = (has_override_rec && resolved_rec.module_active && resolved_rec.uni_equip_id[0])
                                             ? resolved_rec.uni_equip_id
                                             : (lo_equip_id[0] ? lo_equip_id : NULL);
                int32_t kit_pot = (has_override_rec && (resolved_rec.is_stand_in || resolved_rec.is_diy_proto))
                                      ? 1
                                      : lm_seat_potential_for(lm, seat, char_id_s);
                sh_kit_set_loadout(kit_rt, slot, char_id_s, kit_chess_id,
                                   kit_skill_idx, NULL, NULL, kit_mod_id, kit_mod_id ? 1 : 0,
                                   kit_pot, mu->star >= 2);
                bool attached = sh_opkit_attach_unit(kit_rt, slot, char_id_s, kit_chess_id,
                                                     subprof, &skill_bb, NULL, NULL, NULL, 0,
                                                     skill.enabled ? &gmeta : NULL);
                if (attached) {
                    lm->last_attached_kits++;
                    if (sh_kit_skill_rt(kit_rt, slot) != NULL || kentry != NULL) {
                        /* Prevent double-firing native ShSkill alongside ShSkillRuntime */
                        int32_t aidx = b->units[slot].ally_idx;
                        if (aidx >= 0 && b->ally_ranges) {
                            b->ally_ranges[aidx].skill.enabled = false;
                        }
                    }
                }
            }
        }

        /* Populate ShCombatSystemsSpec unit entry (bonds, items, garrisons, skill_rt) */
        if (cspec && cspec->unit_spec_count < SH_MAX_ALLIES) {
            ShCsysUnitSpec *us = &cspec->units[cspec->unit_spec_count++];
            memset(us, 0, sizeof(*us));
            us->unit_slot = slot;
            us->is_elite = (mu->star >= 2);
            us->is_ranged = !ground;
            us->is_dollkeeper = (dch && strcmp(dch->sub_profession, "dollkeeper") == 0);
            us->tier = dch ? dch->tier : (cdef->tier > 0 ? (int32_t)cdef->tier : 1);
            us->base_chess_id = cid;
            us->inventory_uid = (int32_t)mu->uid;
            us->skill_rt = kit_rt ? sh_kit_skill_rt(kit_rt, slot) : NULL;

            if (has_override_rec && resolved_rec.bond_count > 0) {
                for (int32_t bk = 0; bk < resolved_rec.bond_count; bk++) {
                    int32_t fbid = sh_bonds_full_id_from_name(resolved_rec.bond_ids[bk]);
                    if (fbid >= 0 && fbid < SH_FBOND_COUNT) {
                        us->bond_mask |= SH_FBOND_BIT(fbid);
                    }
                }
            } else if (dch) {
                for (int32_t bk = 0; bk < dch->bond_count; bk++) {
                    int32_t fbid = sh_bonds_full_id_from_name(dch->bond_ids[bk]);
                    if (fbid >= 0 && fbid < SH_FBOND_COUNT) {
                        us->bond_mask |= SH_FBOND_BIT(fbid);
                    }
                }
            } else {
                for (int32_t bk = 0; bk < cdef->bond_count && bk < 4; bk++) {
                    char btmp[32];
                    const char *bname = resolve_bond_id_str(lm, cdef->bonds[bk], btmp);
                    int32_t fbid = sh_bonds_full_id_from_name(bname);
                    if (fbid >= 0 && fbid < SH_FBOND_COUNT) {
                        us->bond_mask |= SH_FBOND_BIT(fbid);
                    }
                }
            }

            for (int32_t k = 0; k < mu->item_count && k < SH_MATCH_MAX_EQUIP && us->item_count < SH_CSYS_MAX_UNIT_ITEMS; k++) {
                char itmp[32];
                const char *iid = resolve_item_id_str(lm, mu->items[k], itmp);
                if (iid && iid[0]) {
                    copy_str_bounded(us->item_ids[us->item_count++], SH_CSYS_ID_LEN, iid);
                    if (lm->data_store) {
                        int32_t dii = sh_data_find_item(lm->data_store, iid);
                        if (dii >= 0 && lm->data_store->items[dii].give_bond_id[0]) {
                            copy_str_bounded(us->give_bond_id, sizeof(us->give_bond_id),
                                             lm->data_store->items[dii].give_bond_id);
                        }
                    }
                }
            }

            /* Register IN_BATTLE garrisons of this operator */
            if (dch && lm->data_store) {
                for (int32_t gk = 0; gk < dch->garrison_count && cspec->garrison_count < SH_CSYS_MAX_GARRISONS; gk++) {
                    int32_t gi = sh_data_find_garrison(lm->data_store, dch->garrison_ids[gk]);
                    if (gi < 0) continue;
                    const ShGarrisonDef *gdef = &lm->data_store->garrisons[gi];
                    if (strcmp(gdef->event_type, "IN_BATTLE") != 0 &&
                        !sh_garrisons_full_has_handler(gdef->effect_key)) {
                        continue;
                    }
                    ShFullGarrisonSpec *gs = &cspec->garrisons[cspec->garrison_count++];
                    populate_csys_garrison_from_def(gdef, slot, gs);
                    gs->bond_mask = us->bond_mask;
                }
            }
        }
    }
}

static void spawn_player_board_into_battle(ShLiveMatch *lm, int32_t seat, ShBattle *b,
                                           ShKitRuntime *kit_rt, ShCombatSystemsSpec *cspec) {
    bool is_boss_field = (lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active;
    spawn_player_board_into_battle_ex(lm, seat, b, kit_rt, cspec, 0, is_boss_field ? 'L' : '\0');
}

typedef struct LmSeatVisCache {
    int32_t  unit_ids[256];
    uint64_t unit_flags[256];
    double   unit_iv[256];
    int32_t  emitted_unit_count;
} LmSeatVisCache;

static void lm_battle_vis_diff(const ShBattle *b, LmSeatVisCache *vc, ShEventRing *ev_ring) {
    if (!b || !vc || !ev_ring) return;
    static const struct { uint64_t flag; uint8_t st_id; } kVisStatuses[] = {
        { SH_FLAG_STUN,         SH_STATUS_STUN },
        { SH_FLAG_FREEZE,       SH_STATUS_FREEZE },
        { SH_FLAG_COLD,         SH_STATUS_COLD },
        { SH_FLAG_SLEEP,        SH_STATUS_SLEEP },
        { SH_FLAG_BIND,         SH_STATUS_BIND },
        { SH_FLAG_SILENCE,      SH_STATUS_SILENCE },
        { SH_FLAG_FEAR,         SH_STATUS_FEAR },
        { SH_FLAG_TREMBLE,      SH_STATUS_TREMBLE },
        { SH_FLAG_DISARM,       SH_STATUS_DISARM },
        { SH_FLAG_TAUNT,        SH_STATUS_TAUNT },
        { SH_FLAG_LEVITATE,     SH_STATUS_LEVITATE },
        { SH_FLAG_CAMOU,        SH_STATUS_CAMOU },
        { SH_FLAG_STEALTH,      SH_STATUS_STEALTH },
        { SH_FLAG_INVULNERABLE, SH_STATUS_INVULNERABLE },
    };
    int32_t uc = b->unit_count < 256 ? b->unit_count : 256;
    for (int32_t ui = 0; ui < uc; ui++) {
        const ShUnit *u = &b->units[ui];
        uint64_t cur_f = (u->alive && u->deployed && u->has_stats) ? u->s.flags : 0u;
        double cur_iv = (u->alive && u->deployed && u->has_stats && u->s.interval > 0.05) ? u->s.interval : 0.0;
        if (vc->unit_ids[ui] != u->id) {
            vc->unit_ids[ui] = u->id;
            vc->unit_flags[ui] = cur_f;
            vc->unit_iv[ui] = cur_iv;
            if (cur_f != 0u) {
                for (size_t si = 0u; si < sizeof(kVisStatuses) / sizeof(kVisStatuses[0]); si++) {
                    if (cur_f & kVisStatuses[si].flag) {
                        sh_ev_push_status(ev_ring, u->id, kVisStatuses[si].st_id, 1.0);
                    }
                }
            }
            continue;
        }
        uint64_t diff = vc->unit_flags[ui] ^ cur_f;
        if (diff != 0u) {
            for (size_t si = 0u; si < sizeof(kVisStatuses) / sizeof(kVisStatuses[0]); si++) {
                if (diff & kVisStatuses[si].flag) {
                    bool on = (cur_f & kVisStatuses[si].flag) != 0u;
                    sh_ev_push_status(ev_ring, u->id, kVisStatuses[si].st_id, on ? 1.0 : 0.0);
                }
            }
            vc->unit_flags[ui] = cur_f;
        }
        if (cur_iv > 0.05) {
            double prev_iv = vc->unit_iv[ui];
            if (prev_iv > 0.05 && fabs(cur_iv - prev_iv) > prev_iv * 0.03) {
                sh_ev_push_rate(ev_ring, u->id, cur_iv);
                vc->unit_iv[ui] = cur_iv;
            } else if (prev_iv <= 0.05) {
                vc->unit_iv[ui] = cur_iv;
            }
        }
    }
}

static uint8_t lm_compute_atk_vis(const ShBattle *b, const ShUnit *src) {
    if (!b || !src) return SH_ATK_VIS_NONE;
    if (src->side == SH_SIDE_ENEMY) {
        return src->is_ranged_enemy ? SH_ATK_VIS_ENEMY : SH_ATK_VIS_NONE;
    }
    const ShAttackProfile *p = sh_unit_profile_ro(b, src);
    if (!p) return src->proj_vis;
    if (p->is_heal || p->dmg_type == SH_DMG_HEAL) {
        return (src->proj_vis == SH_ATK_VIS_CHAIN_HEAL) ? SH_ATK_VIS_CHAIN_HEAL : SH_ATK_VIS_ORB;
    }
    if (src->proj_vis != SH_ATK_VIS_NONE) return src->proj_vis;
    if (p->ranged || p->projectile_speed > 0.0) {
        return (p->dmg_type == SH_DMG_ARTS) ? SH_ATK_VIS_BOLT : SH_ATK_VIS_ARROW;
    }
    return SH_ATK_VIS_NONE;
}

static void lm_ev_on_deploy(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    if (!b || !ctx || !user_ctx) return;
    ShEventRing *ring = (ShEventRing *)user_ctx;
    int32_t uslot = ctx->unit_slot >= 0 ? ctx->unit_slot : ctx->source_slot;
    if (uslot < 0 || uslot >= b->unit_count) return;
    const ShUnit *u = &b->units[uslot];
    if (u->side != SH_SIDE_ALLY) return;
    sh_ev_push_deploy(ring, u->id, u->x, u->y, (int32_t)u->dir);
}

static void lm_ev_on_before_attack(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    if (!b || !ctx || !user_ctx) return;
    if ((ctx->cancel || ctx->prevented) && !ctx->visual_attack) return;
    ShEventRing *ring = (ShEventRing *)user_ctx;
    int32_t sslot = ctx->source_slot >= 0 ? ctx->source_slot : ctx->unit_slot;
    if (sslot < 0 || sslot >= b->unit_count) return;
    const ShUnit *src = &b->units[sslot];
    if (!src->alive) return;
    uint8_t vis = lm_compute_atk_vis(b, src);

    if (ctx->targets && ctx->target_count > 0) {
        int32_t tn = ctx->target_count > 16 ? 16 : ctx->target_count;
        bool pushed_engage = false;
        for (int32_t i = 0; i < tn; i++) {
            int32_t tslot = ctx->targets[i];
            if (tslot < 0 || tslot >= b->unit_count) continue;
            const ShUnit *tgt = &b->units[tslot];
            if (!tgt->alive) continue;
            if (!pushed_engage && src->side == SH_SIDE_ALLY && tgt->side == SH_SIDE_ENEMY &&
                vis != SH_ATK_VIS_ORB && vis != SH_ATK_VIS_CHAIN_HEAL && src->stat_attacks == 0) {
                sh_ev_push_engage(ring, src->id);
                pushed_engage = true;
            }
            sh_ev_push_atk_vis(ring, src->id, tgt->id, vis);
        }
        return;
    }

    int32_t tslot = ctx->target_slot;
    if (tslot < 0 || tslot >= b->unit_count) return;
    const ShUnit *tgt = &b->units[tslot];
    if (!tgt->alive) return;
    if (src->side == SH_SIDE_ALLY && tgt->side == SH_SIDE_ENEMY &&
        vis != SH_ATK_VIS_ORB && vis != SH_ATK_VIS_CHAIN_HEAL && src->stat_attacks == 0) {
        sh_ev_push_engage(ring, src->id);
    }
    sh_ev_push_atk_vis(ring, src->id, tgt->id, vis);
}

static void lm_ev_on_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    if (!b || !ctx || !user_ctx || ctx->amount < 0.5) return;
    ShEventRing *ring = (ShEventRing *)user_ctx;
    int32_t tslot = ctx->target_slot >= 0 ? ctx->target_slot : ctx->unit_slot;
    if (tslot < 0 || tslot >= b->unit_count) return;
    int32_t src_id = (ctx->source_slot >= 0 && ctx->source_slot < b->unit_count)
                         ? b->units[ctx->source_slot].id : -1;
    sh_ev_push_dmg(ring, src_id, b->units[tslot].id, ctx->amount, (uint8_t)ctx->dmg_type);
}

static void lm_ev_on_heal(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    if (!b || !ctx || !user_ctx || ctx->amount < 0.5) return;
    ShEventRing *ring = (ShEventRing *)user_ctx;
    int32_t tslot = ctx->target_slot >= 0 ? ctx->target_slot : ctx->unit_slot;
    if (tslot < 0 || tslot >= b->unit_count) return;
    int32_t src_id = (ctx->source_slot >= 0 && ctx->source_slot < b->unit_count)
                         ? b->units[ctx->source_slot].id : -1;
    sh_ev_push_heal(ring, src_id, b->units[tslot].id, ctx->amount);
}

static void lm_ev_on_skill_start(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    if (!b || !ctx || !user_ctx) return;
    ShEventRing *ring = (ShEventRing *)user_ctx;
    int32_t uslot = ctx->unit_slot >= 0 ? ctx->unit_slot : ctx->source_slot;
    if (uslot < 0 || uslot >= b->unit_count) return;
    sh_ev_push_skill(ring, b->units[uslot].id, true);
}

static void lm_ev_on_skill_end(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    if (!b || !ctx || !user_ctx) return;
    ShEventRing *ring = (ShEventRing *)user_ctx;
    int32_t uslot = ctx->unit_slot >= 0 ? ctx->unit_slot : ctx->source_slot;
    if (uslot < 0 || uslot >= b->unit_count) return;
    sh_ev_push_skill(ring, b->units[uslot].id, false);
}

static void lm_ev_on_death(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    if (!b || !ctx || !user_ctx) return;
    ShEventRing *ring = (ShEventRing *)user_ctx;
    int32_t uslot = ctx->unit_slot >= 0 ? ctx->unit_slot : ctx->target_slot;
    if (uslot < 0 || uslot >= b->unit_count) return;
    int32_t killer_id = (ctx->source_slot >= 0 && ctx->source_slot < b->unit_count)
                            ? b->units[ctx->source_slot].id : -1;
    sh_ev_push_die(ring, b->units[uslot].id, killer_id);
}

static void lm_ev_on_leak(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    if (!b || !ctx || !user_ctx) return;
    ShEventRing *ring = (ShEventRing *)user_ctx;
    int32_t uslot = ctx->unit_slot >= 0 ? ctx->unit_slot : ctx->source_slot;
    if (uslot < 0 || uslot >= b->unit_count) return;
    sh_ev_push_leak(ring, b->units[uslot].id, b->units[uslot].lpr);
}

static void lm_install_display_event_hooks(ShLiveMatch *lm, int32_t seat) {
    if (!lm || seat < 0 || seat >= SH_MAX_PLAYER_CAPACITY || !lm->battle_buses[seat]) return;
    if (!lm->seat_events[seat]) {
        lm->seat_events[seat] = (ShEventRing *)calloc(1u, sizeof(ShEventRing));
    }
    if (!lm->seat_vis[seat]) {
        lm->seat_vis[seat] = calloc(1u, sizeof(LmSeatVisCache));
    } else {
        memset(lm->seat_vis[seat], 0, sizeof(LmSeatVisCache));
    }
    ShEventRing *ring = lm->seat_events[seat];
    if (!ring) return;
    sh_ev_ring_clear(ring);
    lm->seat_engaged_mask[seat] = 0u;
    ShHookBus *bus = lm->battle_buses[seat];
    /* Low priority (-10000) so SH_HOOK_BEFORE_ATTACK runs AFTER all kit hooks & cancellation checks,
     * yet strictly BEFORE resolve_hit/SH_HOOK_DAMAGED so ['atk', ...] precedes ['dmg', ...] in b.ev! */
    sh_hooks_on(bus, SH_HOOK_DEPLOY,        lm_ev_on_deploy,        ring, -10000, -1, false);
    sh_hooks_on(bus, SH_HOOK_BEFORE_ATTACK, lm_ev_on_before_attack, ring, -10000, -1, false);
    sh_hooks_on(bus, SH_HOOK_DAMAGED,       lm_ev_on_damaged,       ring, -10000, -1, false);
    sh_hooks_on(bus, SH_HOOK_HEAL,          lm_ev_on_heal,          ring, -10000, -1, false);
    sh_hooks_on(bus, SH_HOOK_SKILL_START,   lm_ev_on_skill_start,   ring, -10000, -1, false);
    sh_hooks_on(bus, SH_HOOK_SKILL_END,     lm_ev_on_skill_end,     ring, -10000, -1, false);
    sh_hooks_on(bus, SH_HOOK_DEATH,         lm_ev_on_death,         ring, -10000, -1, false);
    sh_hooks_on(bus, SH_HOOK_ENEMY_LEAK,    lm_ev_on_leak,          ring, -10000, -1, false);
}

static void inject_sp_bounty_spawns(ShLiveMatch *lm, int32_t seat, ShBattle *b) {
    if (!lm || !lm->rules_rt || !b || seat < 0 || seat >= SH_MAX_PLAYER_CAPACITY) return;
    ShRulesSeatState *rst = &lm->rules_rt->seats[seat];
    for (int32_t i = 0; i < rst->bounty_count; ) {
        ShActiveBounty *ab = &rst->bounties[i];
        int32_t cnt = ab->card.count > 0 ? ab->card.count : 1;
        if (cnt > 8) cnt = 8;
        int32_t eidx = (lm->data_store && ab->card.enemy_key[0])
                           ? sh_data_find_enemy(lm->data_store, ab->card.enemy_key)
                           : -1;
        for (int32_t k = 0; k < cnt; k++) {
            ShSpawnEntry se;
            memset(&se, 0, sizeof(se));
            se.time = 3.0 + (double)k * 1.5;
            se.player_idx = 0;
            se.x = (double)SH_BOARD_C1;
            se.y = (double)(SH_BOARD_R0 + ((i + k) % 4));
            se.precounted = true;
            if (eidx >= 0) {
                const ShEnemyDef *ed = &lm->data_store->enemies[eidx];
                se.def_id = eidx;
                se.motion = ed->motion;
                se.is_boss = (ed->rank == SH_RANK_BOSS);
                se.block_weight = ed->block_weight > 0 ? ed->block_weight : 1;
                se.lpr = ed->lpr > 0 ? ed->lpr : 1;
                se.base = ed->base;
                se.profile = ed->profile;
                se.hit_area = ed->hit_area;
            } else {
                se.def_id = 2500 + i;
                se.motion = SH_MOTION_GROUND;
                se.block_weight = 1;
                se.lpr = 1;
                se.base.max_hp = 800.0 * (double)(ab->card.tier > 0 ? ab->card.tier : 1);
                se.base.atk = 110.0 * (double)(ab->card.tier > 0 ? ab->card.tier : 1);
                se.base.def = 60.0;
                se.base.aspd = 100.0;
                se.base.bat = 1.6;
                se.base.move_speed = 0.85;
                se.base.melee_apply = true;
                se.base.rank = SH_RANK_ELITE;
                se.profile.dmg_type = SH_DMG_PHYS;
                se.profile.max_targets = 1;
                se.profile.multi_hit = 1;
                se.profile.dmg_mul = 1.0;
                se.profile.splash_mul = 1.0;
                se.profile.elem_id = -1;
            }
            se.route.allow_diagonal = true;
            se.route.leg_count = 1;
            se.route.legs[0].type = SH_LEG_MOVE;
            se.route.legs[0].r = SH_BOARD_R0;
            se.route.legs[0].c = SH_BOARD_C0;
            sh_battle_add_spawn(b, &se);
        }
        ab->rounds_left--;
        if (ab->rounds_left <= 0) {
            for (int32_t j = i; j + 1 < rst->bounty_count; j++) {
                rst->bounties[j] = rst->bounties[j + 1];
            }
            rst->bounty_count--;
        } else {
            i++;
        }
    }
    if (lm->data_store && lm->seat_test_bounty_cnt[seat] > 0u) {
        uint16_t hp_x100 = sh_exp_hp_mul_for_round(
            lm->cfg.enemy_hp_mul_x100 ? lm->cfg.enemy_hp_mul_x100 : 100u,
            lm->cfg.enemy_hp_plan, lm->cfg.enemy_hp_plan_len, lm->round);
        uint16_t atk_x100 = lm->cfg.enemy_atk_mul_x100 ? lm->cfg.enemy_atk_mul_x100 : 100u;
        double hmul = (double)hp_x100 / 100.0;
        double amul = (double)atk_x100 / 100.0;
        for (uint8_t k = 0u; k < lm->seat_test_bounty_cnt[seat] && k < 20u; k++) {
            int32_t eidx = sh_data_find_enemy(lm->data_store, lm->seat_test_bounty_key[seat][k]);
            if (eidx < 0) continue;
            const ShEnemyDef *ed = &lm->data_store->enemies[eidx];
            ShSpawnEntry se;
            memset(&se, 0, sizeof(se));
            se.time = 2.0 + (double)k * 0.8;
            se.player_idx = 0;
            se.x = (double)SH_BOARD_C1;
            se.y = (double)(SH_BOARD_R0 + (k % 4));
            se.precounted = true;
            se.def_id = eidx;
            se.motion = ed->motion;
            se.is_boss = (ed->rank == SH_RANK_BOSS);
            se.block_weight = ed->block_weight > 0 ? ed->block_weight : 1;
            se.lpr = ed->lpr > 0 ? ed->lpr : 1;
            se.base = ed->base;
            if (hmul != 1.0 && se.base.max_hp > 0.0) se.base.max_hp = floor(se.base.max_hp * hmul);
            if (amul != 1.0 && se.base.atk > 0.0)    se.base.atk    = floor(se.base.atk * amul);
            se.profile = ed->profile;
            se.hit_area = ed->hit_area;
            se.route.allow_diagonal = true;
            se.route.leg_count = 1;
            se.route.legs[0].type = SH_LEG_MOVE;
            se.route.legs[0].r = SH_BOARD_R0;
            se.route.legs[0].c = SH_BOARD_C0;
            sh_battle_add_spawn(b, &se);
        }
        lm->seat_test_bounty_cnt[seat] = 0u;
    }
}

static double round_combat_limit_real_sec(int32_t round) {
    if (round <= 2) return 45.0;
    if (round <= 5) return 55.0;
    if (round == 6) return 70.0;
    return 85.0;
}

static void live_speed_vote_tally(const ShLiveMatch *lm,
                                  int32_t voter_seats[SH_MAX_PLAYER_CAPACITY],
                                  int32_t *out_voters, int32_t *out_agreed, int32_t *out_need) {
    int32_t alive_online_humans = 0;
    int32_t any_online_humans = 0;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (lm->match.players[s].is_bot) continue;
        if (!lm->seats[s].connected || lm->seats[s].left) continue;
        any_online_humans++;
        if (seat_alive(lm, s)) alive_online_humans++;
    }
    int32_t voters = 0;
    int32_t agreed = 0;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        bool eligible = false;
        if (alive_online_humans > 0) {
            eligible = (!lm->match.players[s].is_bot && lm->seats[s].connected &&
                        !lm->seats[s].left && seat_alive(lm, s));
        } else if (any_online_humans > 0) {
            eligible = (!lm->match.players[s].is_bot && lm->seats[s].connected &&
                        !lm->seats[s].left);
        } else {
            eligible = seat_alive(lm, s);
        }
        if (!eligible) continue;
        if (voter_seats) voter_seats[voters] = s;
        voters++;
        if (lm->seats[s].speed_vote) agreed++;
    }
    int32_t need = (voters <= 1) ? 1 : (int32_t)ceil(0.75 * (double)voters);
    if (out_voters) *out_voters = voters;
    if (out_agreed) *out_agreed = agreed;
    if (out_need)   *out_need   = need;
}

static void lm_cancel_kick_vote(ShLiveMatch *lm, const char *reason);

static void lm_build_boss_pairs(ShLiveMatch *lm) {
    if (!lm) return;
    lm->boss_pair_count = 0;
    for (int32_t s = 0; s < SH_MAX_PLAYER_CAPACITY; s++) {
        lm->seat_boss_pair_idx[s] = -1;
        lm->seat_boss_partner[s] = -1;
    }
    int32_t alive[SH_MAX_PLAYER_CAPACITY];
    int32_t na = 0;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (seat_alive(lm, s)) alive[na++] = s;
    }
    if (na <= 0) return;
    if (na > 2) {
        ShRng prng;
        uint32_t pseed = lm->match_seed ^ ((uint32_t)lm->round * UINT32_C(0x85EBCA6B));
        sh_rng_init(&prng, pseed ? pseed : 1u);
        for (int32_t i = na - 1; i > 0; i--) {
            int32_t j = sh_rng_int(&prng, i + 1);
            int32_t tmp = alive[i]; alive[i] = alive[j]; alive[j] = tmp;
        }
    }
    for (int32_t i = 0; i < na; i += 2) {
        int32_t pi = lm->boss_pair_count++;
        int32_t p0 = alive[i];
        int32_t p1 = (i + 1 < na) ? alive[i + 1] : -1;
        lm->boss_pairs[pi][0] = p0;
        lm->boss_pairs[pi][1] = p1;
        lm->seat_boss_pair_idx[p0] = pi;
        lm->seat_boss_partner[p0] = p1;
        if (p1 >= 0) {
            lm->seat_boss_pair_idx[p1] = pi;
            lm->seat_boss_partner[p1] = p0;
        }
    }
}

static void start_combat_phase(ShLiveMatch *lm, int64_t now_ms) {
    bool is_boss = (lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active;
    const ShGrid *grid = get_active_grid(lm);

    /* Cancel any active kick vote on prep end */
    if (lm->kick_vote_active) {
        lm_cancel_kick_vote(lm, "prepEnd");
    }
    lm->has_unite_result = false;
    lm->unite_active = false;
    for (int32_t s = 0; s < SH_MAX_PLAYER_CAPACITY; s++) {
        lm->seats[s].pending_lp_loss = 0;
        lm->seats[s].unite_left = 0;
        lm->seats[s].prev_battle_boss_dmg = 0.0;
    }
    lm->last_b_pool_emit_ms = 0;
    lm->last_b_pool_hp_sent = -1;
    lm->last_b_pool_team_lp_sent = -1;

    /* Apply standing 2x speed vote at battle start (official speedVote.js _applySpeedVote):
     * votes never change a running battle's speed; each battle locks in the consensus at start. */
    if (lm->combat_speed <= 2) {
        int32_t sv_voters = 0, sv_agreed = 0, sv_need = 1;
        live_speed_vote_tally(lm, NULL, &sv_voters, &sv_agreed, &sv_need);
        lm->combat_speed = (sv_voters > 0 && sv_agreed >= sv_need) ? 2 : 1;
    }

    /* Multi-human timed AFK idle-round check at PREP end (default limit = 2 rounds) */
    if (!lm->is_test && lm->data_store != NULL && lm->round >= 2 && !live_is_solo_untimed(lm)) {
        int32_t alive_humans = 0;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (seat_alive(lm, s) && !lm->match.players[s].is_bot) alive_humans++;
        }
        if (alive_humans >= 2) {
            const int32_t afk_limit = 2;
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if (!seat_alive(lm, s) || lm->match.players[s].is_bot) continue;
                ShLiveSeat *ls = &lm->seats[s];
                ShMatchPlayer *mp = &lm->match.players[s];
                if (!ls->connected || ls->autoplay) continue;
                bool can_act = (mp->gold >= 2 || count_board_units_p(mp) < mp->deploy_cap);
                if (!ls->afk_acted_this_prep && can_act) {
                    ls->afk_rounds++;
                    if (ls->afk_rounds == afk_limit - 1) {
                        ls->afk_warn = true;
                        lm_push_toast(lm, s, "warn", "本回合未进行任何操作，下回合继续挂机将被移出对局");
                    } else if (ls->afk_rounds >= afk_limit) {
                        ls->afk_warn = false;
                        ls->left = true;
                        ls->connected = false;
                        mp->eliminated = 1;
                        mp->ready = 1;
                        if (ls->eliminated_round == 0) ls->eliminated_round = lm->round;
                        lm->pending_afk_removed_seat = s;
                        lm_release_seat_pool_units(lm, s);
                        lm_reassign_watchers_after_departure(lm, s);
                        char rmbuf[160];
                        snprintf(rmbuf, sizeof(rmbuf), "{\"t\":\"m.removed\",\"reason\":\"afk\",\"rounds\":%d}", (int)ls->afk_rounds);
                        lm_push_pending_msg(lm, s, rmbuf);
                        ShJsonBuf njb;
                        jbuf_init(&njb, lm->pending_notice_json, sizeof(lm->pending_notice_json));
                        JBUF_LIT(&njb, "{\"t\":\"m.notice\",\"kind\":\"afkRemoved\",\"playerId\":");
                        jbuf_str(&njb, lm->player_ids[s]);
                        JBUF_LIT(&njb, ",\"name\":");
                        jbuf_str(&njb, lm->player_names[s]);
                        JBUF_LIT(&njb, ",\"rounds\":");
                        jbuf_i64(&njb, ls->afk_rounds);
                        jbuf_char(&njb, '}');
                        (void)jbuf_finish(&njb);
                        mark_dirty_seat(lm, s, true);
                    }
                } else {
                    ls->afk_rounds = 0;
                    ls->afk_warn = false;
                }
            }
        }
    }

    /* Fire PREP_END hooks across bands/garrisons/items/effects before combat begins */
    if (lm->rules_rt) {
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (!seat_alive(lm, s)) continue;
            ShRuleEvent pev;
            memset(&pev, 0, sizeof(pev));
            pev.round = lm->round;
            sh_match_rules_dispatch(lm->rules_rt, s, SH_RHOOK_PREP_END, &pev);
            if (lm->data_store && !sh_band_keeps_funds(lm->rules_rt, s)) {
                lm->match.players[s].gold = 0;
            }
            sync_seat_bonds(lm, s);
        }
        if (is_boss && !lm->hidden_core_active) {
            sh_hidden_core_begin_final_assault(&lm->rules_rt->hidden_core, lm->rules_rt);
            lm->rules_rt->hidden_core.team_lp = lm->team_lp;
            lm->rules_rt->hidden_core.team_max_lp = lm->team_max_lp;
            if (lm->data_store && lm->cfg.shared_boss_hp <= 0.0 &&
                lm->rules_rt->hidden_core.pool.max_hp > 0.0) {
                lm->shared_boss_max_hp = lm->rules_rt->hidden_core.pool.max_hp;
                lm->shared_boss_hp = lm->rules_rt->hidden_core.pool.hp;
            }
        }
    }

    if (is_boss && lm->data_store) {
        lm_build_boss_pairs(lm);
        if (!lm->hidden_core_active) {
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if (seat_alive(lm, s)) lm->seats[s].lp_at_final = lm->match.players[s].hp;
            }
        }
    } else {
        lm->boss_pair_count = 0;
        for (int32_t s = 0; s < SH_MAX_PLAYER_CAPACITY; s++) {
            lm->seat_boss_pair_idx[s] = -1;
            lm->seat_boss_partner[s] = -1;
        }
    }

    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (seat_alive(lm, s)) {
            lm->seats[s].watch_seat = s;
        } else if (!lm->match.players[s].is_bot && !lm->seats[s].left) {
            int32_t fs = sh_live_match_resolve_follow_seat(lm, lm->seats[s].watch_pref_seat, s);
            if (fs >= 0) lm->seats[s].watch_seat = fs;
        }
    }
    ShMatchPhase cphase = lm->data_store
                              ? (lm->hidden_core_active ? SH_PHASE_HIDDEN_CORE
                                                        : (is_boss ? SH_PHASE_FINAL_ASSAULT : SH_PHASE_COMBAT))
                              : SH_PHASE_COMBAT;
    lm->phase = cphase;
    lm->match.phase = (uint32_t)cphase;
    lm->phase_started_ms = now_ms;
    double real_limit_s = round_combat_limit_real_sec(lm->round);
    int32_t spd_mult = lm->combat_speed > 0 ? lm->combat_speed : 1;
    lm->boss_overtime_at_ms = 0;
    if (lm->data_store) {
        if (is_boss) {
            lm->phase_deadline_ms = now_ms + (int64_t)(120000 / spd_mult);
            bool any_bot = false;
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if (!lm->seats[s].left && lm->match.players[s].is_bot) { any_bot = true; break; }
            }
            int64_t ot_real_ms = (lm->match.num_players > 1 && any_bot) ? 150000 : 120000;
            lm->boss_overtime_at_ms = now_ms + (int64_t)(ot_real_ms / spd_mult);
        } else {
            lm->phase_deadline_ms = now_ms + (int64_t)((real_limit_s * 1000.0) / (double)spd_mult);
        }
    } else {
        lm->phase_deadline_ms = now_ms + lm->cfg.combat_timeout_ms;
    }
    lm->last_tick_ms = now_ms;
    lm->combat_accum_ms = 0.0;
    lm->battle_seq++;
    lm->b_start_pending = true;
    lm->last_attached_kits = 0;
    lm->last_attached_enemies = 0;
    lm->last_attached_systems = 0;

    double wire_speed = (double)spd_mult * (lm->data_store ? 2.0 : 1.0);
    sh_wire_tracker_init(&lm->wire, wire_speed, lm->cfg.snap_hz, now_ms);
    sh_ev_ring_clear(&lm->events);

    ShCombatSystemsSpec *cspec = (ShCombatSystemsSpec *)calloc(1u, sizeof(ShCombatSystemsSpec));

    for (int32_t s = 0; s < lm->match.num_players; s++) {
        teardown_seat_battle(lm, s);

        ShLiveSeat *ls = &lm->seats[s];
        ls->battle_done = !seat_alive(lm, s);
        ls->last_snap_tick = -999999;
        ls->last_sync_tick = -999999;
        ls->emitted_unit_count = 0;
        ls->prev_killed = 0;
        ls->prev_leaked = 0;
        ls->prev_boss_hp = lm->shared_boss_hp;

        if (!seat_alive(lm, s)) continue;

        /* Paired boss battle: right-side partner shares left-side owner's ShBattle */
        int32_t boss_partner = -1;
        if (is_boss && lm->data_store && lm->seat_boss_pair_idx[s] >= 0) {
            int32_t bpi = lm->seat_boss_pair_idx[s];
            if (bpi < lm->boss_pair_count) {
                if (lm->boss_pairs[bpi][1] == s) {
                    ls->battle_done = true;
                    continue;
                }
                boss_partner = lm->boss_pairs[bpi][1];
            }
        }

        /* Lazily allocate per-seat reusable combat runtimes once per match (zero per-tick malloc) */
        if (!lm->battle_buses[s]) {
            lm->battle_buses[s] = (ShHookBus *)calloc(1u, sizeof(ShHookBus));
            if (lm->battle_buses[s]) sh_hooks_init(lm->battle_buses[s]);
        }
        if (!lm->battle_kits[s])    lm->battle_kits[s]    = sh_kit_runtime_create();
        if (!lm->battle_enemies[s]) lm->battle_enemies[s] = (ShEnemyFullCtx *)calloc(1u, sizeof(ShEnemyFullCtx));
        if (!lm->battle_systems[s]) lm->battle_systems[s] = (ShCombatSystemsCtx *)calloc(1u, sizeof(ShCombatSystemsCtx));

        ShBattleConfig bcfg;
        sh_battle_config_default(&bcfg);
        uint32_t salt_seed = lm->match_seed ^ ((uint32_t)lm->round * UINT32_C(2654435761))
                                            ^ ((uint32_t)(s + 1) * UINT32_C(2246822519));
        bcfg.seed = salt_seed ? salt_seed : 1u;
        bcfg.kind = lm->hidden_core_active ? SH_BATTLE_HIDDEN : (is_boss ? SH_BATTLE_BOSS : SH_BATTLE_NORMAL);
        if (lm->data_store) {
            bcfg.rect = is_boss ? (ShRect){ 0, 5, 0, 20 } : (ShRect){ 9, 12, 0, 10 };
        }
        bcfg.time_limit = lm->data_store
                              ? (is_boss ? 900.0 : (real_limit_s * 2.0))
                              : lm->cfg.battle_time_limit;
        bcfg.has_shared_boss = is_boss;
        bcfg.shared_boss_hp = lm->shared_boss_hp;
        bcfg.shared_boss_max_hp = lm->shared_boss_max_hp;

        ShBattle *b = sh_battle_create(&bcfg);
        if (!b) continue;
        sh_battle_reserve(b, 64, 16, 32, 32);

        if (lm->battle_buses[s]) {
            sh_hooks_reset(lm->battle_buses[s]);
            sh_battle_attach_hooks(b, lm->battle_buses[s]);
            lm_install_display_event_hooks(lm, s);
        }

        if (grid) {
            sh_battle_attach_shared_grid(b, grid);
        }

        sh_battle_add_player(b, (int32_t)lm->match.players[s].player_id, 0, false, true);
        if (boss_partner >= 0 && seat_alive(lm, boss_partner)) {
            sh_battle_add_player(b, (int32_t)lm->match.players[boss_partner].player_id, 1, false, true);
        }

        /* 1. Attach full 322 enemies/bosses/regulation/saltCannon system */
        if (lm->battle_enemies[s] && sh_enemies_full_init(lm->battle_enemies[s], b, lm->data_store)) {
            lm->last_attached_enemies++;
        }

        /* 2. Install full 277 operator kit runtime on shared hook bus */
        if (lm->battle_kits[s] && lm->battle_buses[s]) {
            sh_kit_runtime_reset(lm->battle_kits[s]);
            sh_kit_runtime_install(lm->battle_kits[s], b, lm->battle_buses[s], lm->opkit_registry);
        }

        /* 3. Prepare ShCombatSystemsSpec (27 bonds / 136 items / 34 garrisons / 40 bands) */
        if (cspec) {
            sh_combat_systems_spec_init(cspec);
            cspec->ctx = lm->battle_systems[s];
            ShCsysPlayerSpec *ps = &cspec->players[0];
            char bnd_tmp[32];
            const char *bstr = resolve_band_id_str(lm, s, bnd_tmp);
            if (bstr) copy_str_bounded(ps->band_id, sizeof(ps->band_id), bstr);
            ps->is_standard_mode = (parse_difficulty_idx(lm->difficulty) == 0);
            ps->gained_chess_round = lm->rules_rt ? lm->rules_rt->seats[s].round_gained_chess : 0;
            ps->disable_in_battle_layers = (lm->data_store != NULL && is_boss);

            if (lm->rules_rt && lm->rules_catalog) {
                const ShRulesSeatState *rst = &lm->rules_rt->seats[s];
                int32_t rnb = lm->rules_catalog->bond_count;
                if (rnb > SH_RULES_MAX_BONDS) rnb = SH_RULES_MAX_BONDS;
                for (int32_t rbi = 0; rbi < rnb; rbi++) {
                    const char *bname = lm->rules_catalog->bonds[rbi].bond_id;
                    int32_t fbid = sh_bonds_full_id_from_name(bname);
                    if (fbid < 0 || fbid >= SH_FBOND_COUNT) continue;
                    bool active = (rst->bond_active_mask & (UINT32_C(1) << (uint32_t)rbi)) != 0u;
                    ps->bonds[fbid].active = active;
                    ps->bonds[fbid].count = rst->bond_counts[rbi];
                    ps->bonds[fbid].tier = rst->bond_tiers[rbi];
                    ps->bonds[fbid].layers = rst->layers[rbi];
                    ps->bonds[fbid].temp_layers = rst->temp_layers[rbi];
                }
            } else {
                const ShMatchPlayer *mp = &lm->match.players[s];
                int32_t nb = lm->match.catalog ? lm->match.catalog->num_bonds : 0;
                if (nb > SH_MATCH_MAX_BONDS) nb = SH_MATCH_MAX_BONDS;
                for (int32_t bi = 0; bi < nb; bi++) {
                    char bond_tmp[32];
                    const char *bname = resolve_bond_id_str(lm, bi, bond_tmp);
                    int32_t fbid = sh_bonds_full_id_from_name(bname);
                    if (fbid < 0 || fbid >= SH_FBOND_COUNT) continue;
                    bool active = (mp->bond_active_mask & (UINT32_C(1) << (uint32_t)bi)) != 0u;
                    ps->bonds[fbid].active = active;
                    ps->bonds[fbid].count = mp->bond_counts[bi];
                    ps->bonds[fbid].tier = calc_bond_tier(lm->match.catalog, bi, mp->bond_counts[bi], active);
                }
            }
        }

        /* 4. Spawn all deployed operators + attach 1:1 operator kits + populate cspec units/garrisons */
        spawn_player_board_into_battle_ex(lm, s, b, lm->battle_kits[s], cspec, 0, is_boss ? 'L' : '\0');
        if (boss_partner >= 0 && seat_alive(lm, boss_partner)) {
            spawn_player_board_into_battle_ex(lm, boss_partner, b, lm->battle_kits[s], cspec, 1, 'R');
        }

        /* 5. Attach full combat systems (bonds, items, garrisons, bands) */
        if (cspec && lm->battle_systems[s]) {
            if (sh_combat_systems_full_attach(b, lm->data_store, cspec) != NULL) {
                lm->last_attached_systems++;
            }
        }

        /* 6. Attach wave + SP_DRAFT bounty spawns (applying experimental enemy HP/ATK multipliers) */
        double round_hp_mul = (double)sh_exp_hp_mul_for_round(
            lm->cfg.enemy_hp_mul_x100, lm->cfg.enemy_hp_plan, lm->cfg.enemy_hp_plan_len, lm->round) / 100.0;
        double round_atk_mul = (lm->cfg.enemy_atk_mul_x100 > 0u)
                                   ? ((double)lm->cfg.enemy_atk_mul_x100 / 100.0)
                                   : 1.0;
        if (round_hp_mul <= 0.0) round_hp_mul = 1.0;
        if (round_atk_mul <= 0.0) round_atk_mul = 1.0;
        bool scale_enemies = (round_hp_mul != 1.0 || round_atk_mul != 1.0);
        if (is_boss && round_hp_mul != 1.0 && b->shared_boss_max_hp > 0.0) {
            b->shared_boss_max_hp = floor(b->shared_boss_max_hp * round_hp_mul);
            b->shared_boss_hp = floor(b->shared_boss_hp * round_hp_mul);
            if (s == 0) {
                lm->shared_boss_max_hp = b->shared_boss_max_hp;
                lm->shared_boss_hp = b->shared_boss_hp;
            }
        }
        const ShWaveTemplate *sw = NULL;
        if (lm->cfg.wave_fn) {
            lm->cfg.wave_fn(lm->cfg.wave_ctx, lm->round, is_boss, s, b);
        } else if (is_boss && lm->boss_wave) {
            sw = lm->boss_wave;
        } else if (lm->cfg.round_waves && lm->round >= 1 &&
                   lm->round <= lm->cfg.round_wave_count &&
                   lm->cfg.round_waves[lm->round - 1] != NULL) {
            sw = lm->cfg.round_waves[lm->round - 1];
        } else if (!is_boss && lm->shared_wave) {
            sw = lm->shared_wave;
        } else {
            build_default_wave(lm, b, lm->round, is_boss);
        }
        if (sw) {
            if (!scale_enemies) {
                sh_battle_attach_shared_wave(b, sw);
            } else {
                for (int32_t wi = 0; wi < sw->count; wi++) {
                    ShSpawnEntry se = sw->entries[wi];
                    if (se.base.max_hp > 0.0) se.base.max_hp = floor(se.base.max_hp * round_hp_mul);
                    if (se.base.atk > 0.0)    se.base.atk    = floor(se.base.atk * round_atk_mul);
                    sh_battle_add_spawn(b, &se);
                }
            }
        } else if (scale_enemies) {
            for (int32_t wi = 0; wi < b->spawn_count; wi++) {
                if (b->spawns[wi].base.max_hp > 0.0) {
                    b->spawns[wi].base.max_hp = floor(b->spawns[wi].base.max_hp * round_hp_mul);
                }
                if (b->spawns[wi].base.atk > 0.0) {
                    b->spawns[wi].base.atk = floor(b->spawns[wi].base.atk * round_atk_mul);
                }
            }
        }

        inject_sp_bounty_spawns(lm, s, b);

        sh_battle_start(b);
        lm->battles[s] = b;
        ls->prev_boss_hp = b->shared_boss_hp;
    }

    free(cspec);

    lm->dirty_public = true;
    mark_dirty_all_priv(lm);
    lm->seq++;
}

static bool all_alive_seats_confirmed_diy(const ShLiveMatch *lm) {
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (seat_alive(lm, s) && !lm->seats[s].diy_bring_confirmed) return false;
    }
    return true;
}

static void finish_custom_check_transition(ShLiveMatch *lm, int64_t now_ms) {
    if (lm->data_store && !live_is_sp_round(lm, 1)) {
        enter_phase(lm, SH_PHASE_ROUND_START, now_ms);
    } else {
        enter_phase(lm, SH_PHASE_SP_DRAFT, now_ms);
    }
}

static void finish_band_draft_transition(ShLiveMatch *lm, int64_t now_ms) {
    sync_team_lp_from_seats(lm);
    if (lm->rules_rt) {
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (seat_alive(lm, s)) sh_band_sync_command(lm->rules_rt, s);
        }
    }
    if (lm->cfg.has_diy_bring) {
        enter_phase(lm, SH_PHASE_CUSTOM_CHECK, now_ms);
        if (all_alive_seats_confirmed_diy(lm)) {
            finish_custom_check_transition(lm, now_ms);
        }
    } else {
        finish_custom_check_transition(lm, now_ms);
    }
}

static int32_t lm_draft_current_turn(const ShLiveMatch *lm) {
    if (!lm || lm->phase != SH_PHASE_BAND_DRAFT) return -1;
    bool is_free = live_is_free_draft(lm);
    bool is_concurrent = is_free || (lm->match.num_players > 4);
    if (is_concurrent) return -1;
    for (int32_t i = 0; i < lm->draft_order_count; i++) {
        int32_t s = lm->draft_order[i];
        if (seat_valid(lm, s) && seat_alive(lm, s) && lm->seats[s].band_id < 0) {
            return s;
        }
    }
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (seat_alive(lm, s) && lm->seats[s].band_id < 0) return s;
    }
    return -1;
}

static void lm_init_band_draft_order(ShLiveMatch *lm, int64_t now_ms) {
    bool untimed = live_is_solo_untimed(lm);
    bool is_concurrent = live_is_free_draft(lm) || (lm->match.num_players > 4);
    lm->draft_order_count = 0;
    lm->draft_turn_pos = 0;
    /* Humans first, then bots (official MatchPhases.humansFirst) */
    for (int32_t pass = 0; pass < 2; pass++) {
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (!seat_alive(lm, s)) continue;
            bool is_bot = (lm->match.players[s].is_bot != 0);
            if ((pass == 0 && !is_bot) || (pass == 1 && is_bot)) {
                lm->draft_order[lm->draft_order_count++] = s;
            }
        }
    }
    for (int32_t s = 0; s < SH_MAX_PLAYER_CAPACITY; s++) {
        lm->draft_skips_left[s] = (untimed || is_concurrent || lm->match.num_players <= 1) ? 0 : 1;
    }
    lm->draft_turn_deadline_ms = untimed ? 0 : (now_ms + lm->cfg.band_draft_ms);
}

static void lm_complete_setup_reroll(ShLiveMatch *lm, int64_t now_ms) {
    if (!lm) return;
    uint32_t vid = lm->reroll_vote_id;
    lm->reroll_vote_active = false;
    lm->reroll_vote_deadline_ms = 0;
    lm->reroll_vote_saved_rem_ms = 0;
    lm->setup_revision++;

    /* Re-draw stageId and bossId deterministically from match_seed + setup_revision */
    if (lm->data_store) {
        ShRng rrng;
        uint32_t rseed = lm->match_seed ^ ((uint32_t)lm->setup_revision * UINT32_C(0x9E3779B9));
        sh_rng_init(&rrng, rseed ? rseed : 1u);
        if (lm->data_store->stage_count > 1) {
            int32_t active_stages[SH_DATA_MAX_STAGES];
            int32_t ac = 0;
            for (int32_t i = 0; i < lm->data_store->stage_count && ac < SH_DATA_MAX_STAGES; i++) {
                if (lm->data_store->stages[i].active) active_stages[ac++] = i;
            }
            if (ac > 0) {
                int32_t pick = active_stages[sh_rng_int(&rrng, ac)];
                if (ac > 1 && strcmp(lm->data_store->stages[pick].id, lm->stage_id) == 0) {
                    pick = active_stages[(sh_rng_int(&rrng, ac - 1) + 1) % ac];
                }
                copy_str_bounded(lm->stage_id, sizeof(lm->stage_id), lm->data_store->stages[pick].id);
            }
        }
        if (lm->data_store->boss_count > 1) {
            int32_t normal_bosses[SH_DATA_MAX_BOSSES];
            int32_t bc = 0;
            for (int32_t i = 0; i < lm->data_store->boss_count && bc < SH_DATA_MAX_BOSSES; i++) {
                if (!lm->data_store->bosses[i].hidden) normal_bosses[bc++] = i;
            }
            if (bc > 0) {
                int32_t bpick = normal_bosses[sh_rng_int(&rrng, bc)];
                copy_str_bounded(lm->boss_id, sizeof(lm->boss_id), lm->data_store->bosses[bpick].boss_id);
            }
        }
    }

    uint8_t new_banned[SH_MAX_CHESS_DEFS];
    bool has_new_banned = false;
    int32_t diff_idx = parse_difficulty_idx(lm->difficulty);
    draw_match_setup_rules(lm, lm->match_seed, diff_idx,
                           lm->match.num_players <= 1, NULL,
                           new_banned, &has_new_banned);
    lm->match.disabled_bond_mask = lm->drawn_disabled_bond_mask | lm->static_disabled_bond_mask;
    if (has_new_banned && lm->match.catalog) {
        int32_t nc = lm->match.catalog->num_chess < SH_MAX_CHESS_DEFS
                         ? lm->match.catalog->num_chess : SH_MAX_CHESS_DEFS;
        for (int32_t c = 0; c < nc; c++) {
            lm->match.pool.entries[c].active = new_banned[c] ? 0u : 1u;
        }
    }
    clear_all_ready(lm);
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (lm->match.players[s].is_bot) lm->match.players[s].ready = 1;
        lm_resolve_seat_diy(lm, s, true);
    }
    bool untimed = live_is_solo_untimed(lm);
    lm->phase_deadline_ms = untimed ? 0 : (now_ms + lm->cfg.info_check_ms);
    snprintf(lm->pending_notice_json, sizeof(lm->pending_notice_json),
             "{\"t\":\"m.notice\",\"kind\":\"rerollPassed\",\"voteId\":%u,\"setupRevision\":%d}",
             vid, (int)lm->setup_revision);
    lm->dirty_public = true;
    mark_dirty_all_priv(lm);
    lm->seq++;
}

static void lm_cancel_reroll_vote(ShLiveMatch *lm, const char *reason, int32_t by_seat, int64_t now_ms) {
    if (!lm || !lm->reroll_vote_active) return;
    uint32_t vid = lm->reroll_vote_id;
    int64_t rem = lm->reroll_vote_saved_rem_ms;
    lm->reroll_vote_active = false;
    lm->reroll_vote_deadline_ms = 0;
    lm->reroll_vote_saved_rem_ms = 0;
    if (lm->phase == SH_PHASE_INFO_CHECK) {
        if (rem > 0) lm->phase_deadline_ms = now_ms + rem;
        if (strcmp(reason, "cancelled") == 0) {
            if (by_seat >= 0 && seat_valid(lm, by_seat)) {
                snprintf(lm->pending_notice_json, sizeof(lm->pending_notice_json),
                         "{\"t\":\"m.notice\",\"kind\":\"rerollCancelled\",\"voteId\":%u,\"by\":\"%s\"}",
                         vid, lm->player_ids[by_seat]);
            } else {
                snprintf(lm->pending_notice_json, sizeof(lm->pending_notice_json),
                         "{\"t\":\"m.notice\",\"kind\":\"rerollCancelled\",\"voteId\":%u,\"by\":null}", vid);
            }
        } else {
            snprintf(lm->pending_notice_json, sizeof(lm->pending_notice_json),
                     "{\"t\":\"m.notice\",\"kind\":\"rerollFailed\",\"voteId\":%u,\"reason\":\"%s\"}",
                     vid, reason);
        }
        lm->dirty_public = true;
        lm->seq++;
    }
}

static void lm_settle_reroll_vote(ShLiveMatch *lm, int64_t now_ms) {
    if (!lm || !lm->reroll_vote_active) return;
    int32_t voters = __builtin_popcount(lm->reroll_vote_voters_mask);
    int32_t agreed = __builtin_popcount(lm->reroll_vote_agreed_mask);
    int32_t rejected = __builtin_popcount(lm->reroll_vote_rejected_mask);
    if (voters <= 0) { lm_cancel_reroll_vote(lm, "cancelled", -1, now_ms); return; }
    lm->reroll_vote_need = (int32_t)((3 * voters + 3) / 4); /* ceil(0.75 * voters) */
    if (agreed >= lm->reroll_vote_need) {
        lm_complete_setup_reroll(lm, now_ms);
        return;
    }
    if (voters - rejected < lm->reroll_vote_need) {
        lm_cancel_reroll_vote(lm, "rejected", -1, now_ms);
        return;
    }
    lm->dirty_public = true;
    lm->seq++;
}

ShLiveErr sh_live_match_request_setup_reroll(ShLiveMatch *lm, int32_t seat,
                                             int32_t revision, int64_t now_ms) {
    if (!lm || !seat_valid(lm, seat)) return SH_LIVE_ERR_INVALID_SEAT;
    if (lm->phase != SH_PHASE_INFO_CHECK) return SH_LIVE_ERR_WRONG_PHASE;
    if (lm->match.players[seat].is_bot || lm->seats[seat].left || !lm->seats[seat].connected) {
        return SH_LIVE_ERR_INVALID_SEAT;
    }
    if (revision >= 0 && revision != lm->setup_revision) return SH_LIVE_ERR_BAD_TARGET;
    if (lm->reroll_vote_active) return SH_LIVE_ERR_WRONG_PHASE;
    if (lm->seat_reroll_proposed_rev[seat] == lm->setup_revision) return SH_LIVE_ERR_BAD_TARGET;
    if (lm->last_reroll_vote_ms > 0 && now_ms - lm->last_reroll_vote_ms < 300) {
        return SH_LIVE_ERR_WRONG_PHASE;
    }
    lm->last_reroll_vote_ms = now_ms;
    lm->seat_reroll_proposed_rev[seat] = lm->setup_revision;

    uint32_t vmask = 0u;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!lm->match.players[s].is_bot && !lm->seats[s].left && lm->seats[s].connected) {
            vmask |= (UINT32_C(1) << (uint32_t)s);
        }
    }
    int32_t voters = __builtin_popcount(vmask);
    if (voters <= 0) return SH_LIVE_ERR_INVALID_SEAT;

    lm->reroll_vote_active = true;
    lm->reroll_vote_id = ++lm->reroll_vote_seq;
    lm->reroll_vote_proposer = seat;
    lm->reroll_vote_voters_mask = vmask;
    lm->reroll_vote_agreed_mask = (UINT32_C(1) << (uint32_t)seat);
    lm->reroll_vote_rejected_mask = 0u;
    lm->reroll_vote_need = (int32_t)((3 * voters + 3) / 4);
    lm->reroll_vote_saved_rem_ms = (lm->phase_deadline_ms > now_ms) ? (lm->phase_deadline_ms - now_ms) : 0;
    lm->phase_deadline_ms = 0;
    lm->reroll_vote_deadline_ms = now_ms + 20000;

    lm_settle_reroll_vote(lm, now_ms);
    return SH_LIVE_OK;
}

ShLiveErr sh_live_match_cancel_setup_reroll(ShLiveMatch *lm, int32_t seat,
                                            uint32_t vote_id, int64_t now_ms) {
    if (!lm || !seat_valid(lm, seat)) return SH_LIVE_ERR_INVALID_SEAT;
    if (lm->phase != SH_PHASE_INFO_CHECK || !lm->reroll_vote_active) return SH_LIVE_ERR_WRONG_PHASE;
    if (vote_id > 0u && vote_id != lm->reroll_vote_id) return SH_LIVE_ERR_BAD_TARGET;
    lm_cancel_reroll_vote(lm, "cancelled", seat, now_ms);
    return SH_LIVE_OK;
}

#define SH_REVIVAL_COST          10
#define SH_REVIVAL_MIN_DONOR_LP  11
#define SH_REVIVAL_WINDOW_MS     15000
#define SH_KICK_VOTE_MS          30000

static bool lm_revival_enabled(const ShLiveMatch *lm) {
    return lm && ((lm->cfg.exp_flags & SH_EXP_REVIVAL) != 0u) && lm->match.num_players >= 2;
}

static bool lm_revival_donor_eligible(const ShLiveMatch *lm, int32_t s) {
    if (!lm || !seat_valid(lm, s)) return false;
    const ShMatchPlayer *p = &lm->match.players[s];
    const ShLiveSeat *ls = &lm->seats[s];
    if (ls->left || p->eliminated || ls->pending_death) return false;
    if (p->hp < SH_REVIVAL_MIN_DONOR_LP) return false;
    return (lm->revival_donor_mask & (UINT32_C(1) << (uint32_t)s)) != 0u;
}

static bool lm_revival_donor_for(const ShLiveMatch *lm, int32_t donor, int32_t target) {
    if (!lm || donor == target || !seat_valid(lm, donor) || !seat_valid(lm, target)) return false;
    if (lm->match.players[donor].is_bot && lm->match.players[target].is_bot) return false;
    return true;
}

static bool lm_revival_target_eligible(const ShLiveMatch *lm, int32_t s) {
    if (!lm || !seat_valid(lm, s)) return false;
    const ShMatchPlayer *p = &lm->match.players[s];
    const ShLiveSeat *ls = &lm->seats[s];
    return ls->pending_death && p->eliminated && !ls->left && !ls->revived;
}

static void lm_snapshot_seat_out_result(ShLiveMatch *lm, int32_t seat, int64_t now_ms);

static void lm_release_seat_pool_units(ShLiveMatch *lm, int32_t seat) {
    if (!lm || !seat_valid(lm, seat)) return;
    ShMatchPlayer *p = &lm->match.players[seat];
    ShSharedPool *sp = sh_match_pool_for(&lm->match, seat);
    bool returned_any = false;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (p->board[i].active && p->board[i].kind == SH_PIECE_CHESS) {
            int32_t copies = (p->board[i].star >= 2) ? 3 : 1;
            if (sp) (void)sh_shared_pool_give(sp, p->board[i].chess_idx, copies);
            p->board[i].active = 0;
            returned_any = true;
        }
    }
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (p->hand[i].active && p->hand[i].kind == SH_PIECE_CHESS) {
            int32_t copies = (p->hand[i].star >= 2) ? 3 : 1;
            if (sp) (void)sh_shared_pool_give(sp, p->hand[i].chess_idx, copies);
            p->hand[i].active = 0;
            returned_any = true;
        }
    }
    for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) {
        if (p->bench[i].active && p->bench[i].kind == SH_PIECE_CHESS) {
            int32_t copies = (p->bench[i].star >= 2) ? 3 : 1;
            if (sp) (void)sh_shared_pool_give(sp, p->bench[i].chess_idx, copies);
            p->bench[i].active = 0;
            returned_any = true;
        }
    }
    if (returned_any) lm_mark_pool_peers_dirty(lm, seat);
}

static void lm_reassign_watchers_after_departure(ShLiveMatch *lm, int32_t departed_seat) {
    if (!lm || !seat_valid(lm, departed_seat)) return;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (lm->seats[s].left || lm->match.players[s].is_bot) continue;
        bool is_follower = !seat_alive(lm, s);
        if (s == departed_seat || lm->seats[s].watch_seat == departed_seat) {
            int32_t next_s = sh_live_match_resolve_follow_seat(lm, lm->seats[s].watch_pref_seat, s);
            if (next_s >= 0) {
                lm->seats[s].watch_seat = next_s;
                if (is_follower || !sh_phase_is_combat(lm->phase)) {
                    lm->seat_follow_field_pending_mask |= (UINT32_C(1) << (uint32_t)s);
                }
            }
        }
    }
}

static void lm_on_seat_eliminated(ShLiveMatch *lm, int32_t seat, int64_t now_ms) {
    if (!lm || !seat_valid(lm, seat)) return;
    ShMatchPlayer *p = &lm->match.players[seat];
    ShLiveSeat *ls = &lm->seats[seat];
    if (ls->eliminated_round == 0) ls->eliminated_round = lm->round;
    /* Snapshot m.private.out BEFORE releasing board/hand copies back to shared pool */
    lm_snapshot_seat_out_result(lm, seat, now_ms);
    lm_release_seat_pool_units(lm, seat);
    lm_reassign_watchers_after_departure(lm, seat);
    char msg[192];
    snprintf(msg, sizeof(msg), "%s 已被淘汰", lm->player_names[seat]);
    lm_push_ticker(lm, "CUSTOM", 3, lm->player_ids[seat], msg);
    if (!p->is_bot && !ls->left) {
        lm_push_toast(lm, seat, "warn", "目标生命值归零，你已被淘汰，进入观战模式");
    }
}

static void lm_perform_rescue(ShLiveMatch *lm, int32_t donor, int32_t target) {
    ShMatchPlayer *dp = &lm->match.players[donor];
    ShLiveSeat *dls = &lm->seats[donor];
    ShMatchPlayer *tp = &lm->match.players[target];
    ShLiveSeat *tls = &lm->seats[target];

    tls->revived = true;
    tls->pending_death = false;
    tls->revival_unavail_reason[0] = '\0';
    tp->eliminated = 0;
    tp->hp = 1;
    dp->hp -= SH_REVIVAL_COST;
    if (dp->hp < 1) dp->hp = 1;
    dls->lp_lost += SH_REVIVAL_COST;
    sync_team_lp_from_seats(lm);
    snprintf(lm->pending_notice_json, sizeof(lm->pending_notice_json),
             "{\"t\":\"m.notice\",\"kind\":\"revived\",\"donorId\":\"%s\",\"targetId\":\"%s\"}",
             lm->player_ids[donor], lm->player_ids[target]);
    char rmsg[192];
    snprintf(rmsg, sizeof(rmsg), "%s 消耗 %d 点目标生命值救援了 %s",
             lm->player_names[donor], SH_REVIVAL_COST, lm->player_names[target]);
    lm_push_ticker(lm, "CUSTOM", 4, lm->player_ids[donor], rmsg);
    lm_push_toast(lm, SH_EMIT_ALL, "info", rmsg);
    mark_dirty_seat(lm, donor, true);
    mark_dirty_seat(lm, target, true);
}

static bool lm_any_pending_death(const ShLiveMatch *lm) {
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (lm->seats[s].pending_death) return true;
    }
    return false;
}

static void lm_finalize_pending_deaths(ShLiveMatch *lm, const char *reason, int64_t now_ms) {
    lm->revival_window_open = false;
    lm->revival_deadline_ms = 0;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        ShLiveSeat *ls = &lm->seats[s];
        if (!ls->pending_death) continue;
        ls->pending_death = false;
        lm->match.players[s].eliminated = 1;
        lm->match.players[s].hp = 0;
        if (ls->eliminated_round == 0) ls->eliminated_round = lm->round;
        if (reason && reason[0] && ls->revival_unavail_reason[0] == '\0') {
            copy_str_bounded(ls->revival_unavail_reason, sizeof(ls->revival_unavail_reason), reason);
        }
        lm_on_seat_eliminated(lm, s, now_ms);
        mark_dirty_seat(lm, s, true);
    }
}

static bool lm_kick_target_eligible(const ShLiveMatch *lm, int32_t s) {
    if (!lm || !seat_valid(lm, s)) return false;
    const ShMatchPlayer *p = &lm->match.players[s];
    const ShLiveSeat *ls = &lm->seats[s];
    return !p->is_bot && !ls->left && !p->eliminated && !ls->connected &&
           ls->offline_takeover && ls->autoplay;
}

static void lm_cancel_kick_vote(ShLiveMatch *lm, const char *reason) {
    if (!lm || !lm->kick_vote_active) return;
    uint32_t vid = lm->kick_vote_id;
    int32_t tgt = lm->kick_vote_target;
    lm->kick_vote_active = false;
    lm->kick_vote_deadline_ms = 0;
    if (seat_valid(lm, tgt)) {
        snprintf(lm->pending_notice_json, sizeof(lm->pending_notice_json),
                 "{\"t\":\"m.notice\",\"kind\":\"kickCancelled\",\"voteId\":%u,\"targetId\":\"%s\",\"reason\":\"%s\"}",
                 vid, lm->player_ids[tgt], reason ? reason : "cancelled");
    }
    lm->dirty_public = true;
    lm->seq++;
}

static void lm_fail_kick_vote(ShLiveMatch *lm, const char *reason) {
    if (!lm || !lm->kick_vote_active) return;
    uint32_t vid = lm->kick_vote_id;
    int32_t tgt = lm->kick_vote_target;
    lm->kick_vote_active = false;
    lm->kick_vote_deadline_ms = 0;
    if (seat_valid(lm, tgt)) {
        lm->seat_kick_failed_round[tgt] = lm->round;
        snprintf(lm->pending_notice_json, sizeof(lm->pending_notice_json),
                 "{\"t\":\"m.notice\",\"kind\":\"kickFailed\",\"voteId\":%u,\"targetId\":\"%s\",\"reason\":\"%s\"}",
                 vid, lm->player_ids[tgt], reason ? reason : "rejected");
    }
    lm->dirty_public = true;
    lm->seq++;
}

static void lm_settle_kick_vote(ShLiveMatch *lm, int64_t now_ms) {
    if (!lm || !lm->kick_vote_active) return;
    int32_t tgt = lm->kick_vote_target;
    if (!lm_kick_target_eligible(lm, tgt) ||
        (lm->phase != SH_PHASE_SP_DRAFT && lm->phase != SH_PHASE_PREP)) {
        lm_cancel_kick_vote(lm, "targetGone");
        return;
    }
    int32_t voters = __builtin_popcount(lm->kick_vote_voters_mask);
    int32_t agreed = __builtin_popcount(lm->kick_vote_agreed_mask);
    int32_t rejected = __builtin_popcount(lm->kick_vote_rejected_mask);
    if (voters <= 0) { lm_cancel_kick_vote(lm, "empty"); return; }
    lm->kick_vote_need = (voters / 2) + 1;
    if (agreed >= lm->kick_vote_need) {
        uint32_t vid = lm->kick_vote_id;
        lm->kick_vote_active = false;
        lm->kick_vote_deadline_ms = 0;
        lm->seats[tgt].left = true;
        lm->seats[tgt].connected = false;
        lm->seats[tgt].offline_takeover = false;
        lm->match.players[tgt].eliminated = 1;
        lm->match.players[tgt].ready = 1;
        if (lm->seats[tgt].eliminated_round == 0) lm->seats[tgt].eliminated_round = lm->round;
        lm->pending_kicked_seat = tgt;
        lm_release_seat_pool_units(lm, tgt);
        lm_reassign_watchers_after_departure(lm, tgt);
        {
            ShJsonBuf njb;
            jbuf_init(&njb, lm->pending_notice_json, sizeof(lm->pending_notice_json));
            JBUF_LIT(&njb, "{\"t\":\"m.notice\",\"kind\":\"kickPassed\",\"voteId\":");
            jbuf_u64(&njb, vid);
            JBUF_LIT(&njb, ",\"targetId\":");
            jbuf_str(&njb, lm->player_ids[tgt]);
            JBUF_LIT(&njb, ",\"name\":");
            jbuf_str(&njb, lm->player_names[tgt]);
            JBUF_LIT(&njb, ",\"agreed\":");
            jbuf_i64(&njb, agreed);
            JBUF_LIT(&njb, ",\"need\":");
            jbuf_i64(&njb, lm->kick_vote_need);
            jbuf_char(&njb, '}');
            (void)jbuf_finish(&njb);
        }
        {
            char rmbuf[160];
            snprintf(rmbuf, sizeof(rmbuf), "{\"t\":\"m.removed\",\"reason\":\"kicked\",\"rounds\":%d}",
                     (int)(lm->round > 0 ? lm->round : 1));
            lm_push_pending_msg(lm, tgt, rmbuf);
        }
        mark_dirty_seat(lm, tgt, true);
        if (count_alive_seats(lm) == 0 && lm->phase != SH_PHASE_RESULT && lm->phase != SH_PHASE_ENDED) {
            lm->victory = false;
            copy_str_bounded(lm->end_reason, sizeof(lm->end_reason), "eliminated");
            enter_phase(lm, SH_PHASE_RESULT, now_ms);
        }
        return;
    }
    if (voters - rejected < lm->kick_vote_need) {
        lm_fail_kick_vote(lm, "rejected");
        return;
    }
    lm->dirty_public = true;
    lm->seq++;
}

void sh_live_match_set_connected(ShLiveMatch *lm, int32_t seat,
                                 bool connected, bool offline_takeover, int64_t now_ms) {
    if (!lm || !seat_valid(lm, seat)) return;
    ShLiveSeat *ls = &lm->seats[seat];
    if (lm->match.players[seat].is_bot) return;
    bool was_connected = ls->connected;
    ls->connected = connected;
    if (!connected) {
        if (offline_takeover && !ls->offline_takeover) {
            ls->offline_takeover = true;
            ls->autoplay = true;
            if (was_connected) {
                char omsg[192];
                snprintf(omsg, sizeof(omsg), "%s 已离线，由智能体暂代操作", lm->player_names[seat]);
                lm_push_ticker(lm, "CUSTOM", 2, lm->player_ids[seat], omsg);
            }
        }
        uint32_t sbit = (UINT32_C(1) << (uint32_t)seat);
        if (lm->reroll_vote_active && (lm->reroll_vote_voters_mask & sbit)) {
            lm->reroll_vote_voters_mask &= ~sbit;
            lm->reroll_vote_agreed_mask &= ~sbit;
            lm->reroll_vote_rejected_mask &= ~sbit;
            lm_settle_reroll_vote(lm, now_ms);
        }
        if (lm->kick_vote_active && (lm->kick_vote_voters_mask & sbit)) {
            lm->kick_vote_voters_mask &= ~sbit;
            lm->kick_vote_agreed_mask &= ~sbit;
            lm->kick_vote_rejected_mask &= ~sbit;
            lm_settle_kick_vote(lm, now_ms);
        }
        /* Offline Hold: if all non-left humans are disconnected in a live data match, freeze timers & battles */
        if (lm->data_store != NULL && lm->phase != SH_PHASE_RESULT && lm->phase != SH_PHASE_ENDED) {
            int32_t total_h = 0, conn_h = 0;
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if (lm->match.players[s].is_bot || lm->seats[s].left) continue;
                total_h++;
                if (lm->seats[s].connected) conn_h++;
            }
            if (total_h > 0 && conn_h == 0 && !lm->offline_hold) {
                lm->offline_hold = true;
                lm->offline_hold_at_ms = now_ms;
                lm->offline_hold_deadline_ms = now_ms + 300000;
            }
        }
    } else {
        if (lm->offline_hold) {
            int64_t delta = (lm->offline_hold_at_ms > 0 && now_ms > lm->offline_hold_at_ms)
                                ? (now_ms - lm->offline_hold_at_ms) : 0;
            if (delta > 0) {
                if (lm->phase_deadline_ms > 0) lm->phase_deadline_ms += delta;
                if (lm->boss_overtime_at_ms > 0) lm->boss_overtime_at_ms += delta;
            }
            lm->offline_hold = false;
            lm->offline_hold_at_ms = 0;
            lm->offline_hold_deadline_ms = 0;
            lm->last_tick_ms = now_ms;
        }
        if (ls->offline_takeover) {
            ls->offline_takeover = false;
            ls->autoplay = false;
        }
        if (lm->kick_vote_active && lm->kick_vote_target == seat) {
            lm_cancel_kick_vote(lm, "reconnected");
        }
    }
    lm->dirty_public = true;
    lm->seq++;
}

int32_t sh_live_match_take_kicked_seat(ShLiveMatch *lm) {
    if (!lm || lm->pending_kicked_seat < 0) return -1;
    int32_t s = lm->pending_kicked_seat;
    lm->pending_kicked_seat = -1;
    return s;
}

static void enter_phase(ShLiveMatch *lm, ShMatchPhase next_phase, int64_t now_ms) {
    lm->phase = next_phase;
    lm->match.phase = (uint32_t)next_phase;
    lm->phase_started_ms = now_ms;
    bool untimed = live_is_solo_untimed(lm);

    switch (next_phase) {
        case SH_PHASE_INFO_CHECK:
            clear_all_ready(lm);
            lm->phase_deadline_ms = untimed ? 0 : (now_ms + lm->cfg.info_check_ms);
            break;
        case SH_PHASE_BAND_DRAFT:
            clear_all_ready(lm);
            lm_init_band_draft_order(lm, now_ms);
            lm->phase_deadline_ms = untimed ? 0 : (now_ms + lm->cfg.band_draft_ms);
            break;
        case SH_PHASE_CUSTOM_CHECK:
            clear_all_ready(lm);
            lm->phase_deadline_ms = untimed ? 0 : (now_ms + lm->cfg.custom_check_ms);
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if (!seat_alive(lm, s)) continue;
                if (lm->match.players[s].is_bot || lm->seats[s].autoplay) {
                    lm->seats[s].diy_bring_confirmed = true;
                    copy_str_bounded(lm->seats[s].diy_bring_json, sizeof(lm->seats[s].diy_bring_json), "[]");
                }
            }
            break;
        case SH_PHASE_SP_DRAFT:
            clear_all_ready(lm);
            lm->phase_deadline_ms = untimed ? 0 : (now_ms + lm->cfg.sp_draft_ms);
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                lm->seats[s].sp_id = -1;
                if (!seat_alive(lm, s) && !lm->match.players[s].is_bot && !lm->seats[s].left) {
                    int32_t fs = sh_live_match_resolve_follow_seat(lm, lm->seats[s].watch_pref_seat, s);
                    if (fs >= 0) {
                        lm->seats[s].watch_seat = fs;
                        lm->seat_follow_field_pending_mask |= (UINT32_C(1) << (uint32_t)s);
                    }
                }
            }
            if (lm->rules_rt) {
                (void)sh_sp_draft_enter(lm->rules_rt, lm->round, untimed, !untimed, true);
                if (lm->rules_rt->sp.active) {
                    lm->rules_rt->sp.turn_deadline_ms = lm->phase_deadline_ms;
                    if (count_alive_seats(lm) > lm->rules_rt->sp.card_count) {
                        lm->rules_rt->sp.allow_repeat = true;
                    }
                }
            }
            break;
        case SH_PHASE_ROUND_START:
            clear_all_ready(lm);
            lm->phase_deadline_ms = now_ms;
            break;
        case SH_PHASE_PREP:
            clear_all_ready(lm);
            lm->phase_deadline_ms = untimed ? 0 : (now_ms + lm->cfg.prep_ms);
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                lm->seats[s].afk_acted_this_prep = false;
                if (!seat_alive(lm, s) && !lm->match.players[s].is_bot && !lm->seats[s].left) {
                    int32_t fs = sh_live_match_resolve_follow_seat(lm, lm->seats[s].watch_pref_seat, s);
                    if (fs >= 0) {
                        lm->seats[s].watch_seat = fs;
                        lm->seat_follow_field_pending_mask |= (UINT32_C(1) << (uint32_t)s);
                    }
                }
            }
            break;
        case SH_PHASE_COMBAT:
        case SH_PHASE_FINAL_ASSAULT:
        case SH_PHASE_HIDDEN_CORE:
            start_combat_phase(lm, now_ms);
            return;
        case SH_PHASE_UNITE:
            break;
        case SH_PHASE_SETTLE:
            lm->phase_deadline_ms = now_ms;
            break;
        case SH_PHASE_RESULT:
            lm->phase_deadline_ms = now_ms + lm->cfg.result_ms;
            break;
        case SH_PHASE_ENDED:
            lm->phase_deadline_ms = now_ms;
            break;
    }

    lm->dirty_public = true;
    mark_dirty_all_priv(lm);
    lm->seq++;
}

/* =========================================================================
 * Equip Item & Sell Item Helpers
 * ========================================================================= */

static ShMatchUnit *find_seat_unit(ShMatchPlayer *p, uint32_t uid, int32_t *out_area) {
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (p->board[i].active && p->board[i].uid == uid) {
            if (out_area) *out_area = 0;
            return &p->board[i];
        }
    }
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (p->hand[i].active && p->hand[i].uid == uid) {
            if (out_area) *out_area = 1;
            return &p->hand[i];
        }
    }
    for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) {
        if (p->bench[i].active && p->bench[i].uid == uid) {
            if (out_area) *out_area = 2;
            return &p->bench[i];
        }
    }
    return NULL;
}

static void clear_match_unit_slot(ShMatchUnit *u) {
    u->uid = 0;
    u->chess_idx = -1;
    for (int32_t k = 0; k < SH_MATCH_MAX_EQUIP; k++) u->items[k] = -1;
    u->r = -1;
    u->c = -1;
    u->star = 0;
    u->dir = SH_DIR_RIGHT;
    u->pool_copies = 0;
    u->kind = SH_PIECE_EMPTY;
    u->item_count = 0;
    u->active = 0;
}

static int32_t find_free_hand_slot(const ShMatchPlayer *p) {
    for (int32_t i = 0; i < 10 && i < SH_MATCH_HAND_SLOTS; i++) {
        if (!p->hand[i].active) return i;
    }
    return -1;
}

/* Official promotion rewardOffer for human 3-of-a-kind merges:
 * rolls 3 distinct chess at tier = min(shop_level + 1, 6) and queues a merge offer. */
static void queue_human_merge_reward_offer(ShLiveMatch *lm, int32_t seat) {
    if (!lm || !lm->rules_rt || !seat_valid(lm, seat)) return;
    ShRulesSeatState *rst = &lm->rules_rt->seats[seat];
    if (rst->offer_count >= SH_RULES_MAX_OFFERS) return;
    const ShMatchCatalog *cat = lm->match.catalog;
    if (!cat || cat->num_chess <= 0) return;

    ShMatchPlayer *p = &lm->match.players[seat];
    int32_t target_tier = p->level + 1;
    if (target_tier > SH_MAX_TIERS) target_tier = SH_MAX_TIERS;
    if (target_tier < 1) target_tier = 1;

    int32_t cands[3] = { -1, -1, -1 };
    int32_t n_cands = 0;
    for (int32_t oi = 0; oi < 3; oi++) {
        int32_t picked = -1;
        for (int32_t tt = target_tier; tt >= 1 && picked < 0; tt--) {
            for (int32_t att = 0; att < 8; att++) {
                ShPoolRollOpts ro;
                memset(&ro, 0, sizeof(ro));
                ro.exact_tier = tt;
                int32_t r = sh_shared_pool_roll(sh_match_pool_for(&lm->match, seat), &lm->match.rng_shop, &ro);
                if (r < 0 || r >= cat->num_chess) break;
                bool dup = false;
                for (int32_t j = 0; j < n_cands; j++) {
                    if (cands[j] == r) { dup = true; break; }
                }
                if (!dup) {
                    picked = r;
                    break;
                }
            }
        }
        if (picked >= 0) cands[n_cands++] = picked;
    }
    if (n_cands <= 0) return;

    ShRuleOffer *off = &rst->offers[rst->offer_count++];
    memset(off, 0, sizeof(*off));
    off->kind = 1; /* chess */
    copy_str_bounded(off->source, sizeof(off->source), "merge");
    off->tier = target_tier;
    off->picks_left = 1;
    off->count = n_cands;
    for (int32_t i = 0; i < n_cands; i++) {
        char ctmp[32];
        const char *cid_s = resolve_chess_id_str(lm, cands[i], ctmp);
        copy_str_bounded(off->ids[i], sizeof(off->ids[i]), cid_s);
    }
}

static bool validate_board_tile_placement(const ShLiveMatch *lm, int32_t chess_idx,
                                          int32_t r, int32_t c) {
    if (!lm || !lm->data_store || !lm->shared_grid) return true;
    if (!sh_grid_in_bounds(r, c)) return false;
    int32_t k = r * SH_COLS + c;
    const ShTile *t = &lm->shared_grid->tiles[k];
    if (t->build == SH_BUILD_NONE) return false;
    bool ranged = false;
    if (chess_idx >= 0) {
        char ctmp[32];
        const char *cid_s = resolve_chess_id_str(lm, chess_idx, ctmp);
        int32_t dci = sh_data_find_chess(lm->data_store, cid_s);
        if (dci >= 0) {
            ranged = !lm->data_store->chess[dci].position_ground;
        }
    }
    if (ranged) {
        return true; /* ranged/all may use any buildable tile */
    }
    if (lm->shared_grid->obstacle[k] & SH_OB_BLOCK) return false;
    return t->build == SH_BUILD_ALL || t->build == SH_BUILD_MELEE;
}

static ShLiveErr equip_item_impl(ShLiveMatch *lm, int32_t seat, uint32_t item_uid,
                                 uint32_t target_uid, uint32_t replace_uid) {
    ShMatchPlayer *p = &lm->match.players[seat];
    int32_t item_area = -1;
    ShMatchUnit *item = find_seat_unit(p, item_uid, &item_area);
    if (!item || item->kind != SH_PIECE_ITEM || item_area == 0) {
        return SH_LIVE_ERR_BAD_TARGET;
    }

    int32_t dst_area = -1;
    ShMatchUnit *target = find_seat_unit(p, target_uid, &dst_area);
    if (!target || target->kind != SH_PIECE_CHESS) {
        return SH_LIVE_ERR_BAD_TARGET;
    }

    if (replace_uid > 0u) {
        int32_t rslot = -1;
        for (int32_t k = 0; k < target->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
            uint32_t synth_uid = SH_EQUIP_UID_BASE + target->uid * 10u + (uint32_t)(k + 1);
            uint32_t legacy_uid = target->uid * 10u + (uint32_t)(k + 1);
            if (synth_uid == replace_uid || legacy_uid == replace_uid) {
                rslot = k;
                break;
            }
        }
        if (rslot < 0) return SH_LIVE_ERR_BAD_TARGET;
        int16_t old_idx = target->items[rslot];
        int16_t new_idx = item->chess_idx;
        char old_tmp[32], new_tmp[32];
        const char *old_id_s = resolve_item_id_str(lm, old_idx, old_tmp);
        const char *new_id_s = resolve_item_id_str(lm, new_idx, new_tmp);
        /* Official rule (items.js:110-120): replacing an equipped item destroys the old item (no free unequip!) */
        ShSharedItemPool *ipool = sh_match_item_pool_for(&lm->match, seat);
        if (old_idx >= 0 && ipool && old_idx < ipool->num_items) {
            sh_item_pool_on_remove(ipool, old_idx);
        }
        if (lm->rules_rt && old_id_s && old_id_s[0]) {
            (void)sh_item_meta_on_destroy(lm->rules_rt, seat, old_id_s, replace_uid, true);
        }
        clear_match_unit_slot(item);
        target->items[rslot] = new_idx;
        if (lm->rules_rt && new_id_s && new_id_s[0]) {
            (void)sh_item_meta_on_equip(lm->rules_rt, seat, new_id_s, item_uid, target->uid, NULL);
        }
        lm->seats[seat].items_equipped++;
        sync_seat_bonds(lm, seat);
        return SH_LIVE_OK;
    }

    char itmp[32];
    const char *item_id_str = resolve_item_id_str(lm, item->chess_idx, itmp);
    if (lm->rules_rt && lm->rules_catalog && item_id_str && item_id_str[0]) {
        int32_t rii = sh_rules_find_item(lm->rules_catalog, item_id_str);
        if (rii >= 0) {
            const ShItemRuleDef *idef = &lm->rules_catalog->items[rii];
            ShItemCategory cat = sh_item_meta_classify(idef);
            ShRuleEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.round = lm->round;
            ev.piece_uid = item_uid;
            ev.def_idx = item->chess_idx;
            ev.kind = SH_PIECE_ITEM;

            uint8_t prev_item_count = target->item_count;
            ShMatchErr merr;
            if (cat == SH_ITEM_CAT_ART_MAGIC) {
                merr = sh_item_meta_on_art(lm->rules_rt, seat, item_id_str, item_uid, target_uid, &ev);
            } else {
                if (target->item_count >= SH_MATCH_MAX_EQUIP &&
                    cat != SH_ITEM_CAT_CONSUMABLE) {
                    return SH_LIVE_ERR_EQUIP_FULL;
                }
                merr = sh_item_meta_on_equip(lm->rules_rt, seat, item_id_str, item_uid, target_uid, &ev);
            }
            if (merr != SH_MATCH_OK) return map_match_err(merr);

            if (!ev.keep_item) {
                /* Consumable / Art item consumed immediately (e.g. 盟约之币 +1 gold, 随身身份牌 +3 bond layers) */
                int16_t consumed_idx = item->chess_idx;
                clear_match_unit_slot(item);
                if (consumed_idx >= 0 && consumed_idx < lm->match.item_pool.num_items) {
                    sh_item_pool_on_remove(&lm->match.item_pool, consumed_idx);
                }
                lm->seats[seat].items_equipped++;
                sync_seat_bonds(lm, seat);
                return SH_LIVE_OK;
            }
            if (target->item_count > prev_item_count) {
                /* Already attached by sh_item_meta_on_equip */
                clear_match_unit_slot(item);
                lm->seats[seat].items_equipped++;
                sync_seat_bonds(lm, seat);
                return SH_LIVE_OK;
            }
        }
    }

    if (target->item_count >= SH_MATCH_MAX_EQUIP) {
        return SH_LIVE_ERR_EQUIP_FULL;
    }

    target->items[target->item_count++] = item->chess_idx;
    clear_match_unit_slot(item);
    lm->seats[seat].items_equipped++;
    sync_seat_bonds(lm, seat);
    return SH_LIVE_OK;
}

/* =========================================================================
 * C2S Command Dispatcher (sh_live_match_handle_cmd)
 * ========================================================================= */

ShLiveErr sh_live_match_handle_cmd(ShLiveMatch *lm, const ShMatchCmd *cmd, int64_t now_ms) {
    if (!lm || !cmd) return SH_LIVE_ERR_INVALID_ARG;
    if (!seat_valid(lm, cmd->seat)) return SH_LIVE_ERR_INVALID_SEAT;
    if (lm->phase == SH_PHASE_ENDED) return SH_LIVE_ERR_WRONG_PHASE;

    int32_t seat = cmd->seat;
    ShMatchPlayer *p = &lm->match.players[seat];
    ShLiveSeat *ls = &lm->seats[seat];

    /* Commands allowed even after elimination: WATCH, LEAVE, SET_SPEED */
    if (cmd->type == SH_CMD_WATCH) {
        int32_t target = cmd->slot;
        bool is_n_fid = (cmd->field_id_str[0] == 'n' && cmd->field_id_str[1] == ':');
        bool is_unite_fid = false;
        if (is_n_fid) {
            target = sh_live_match_resolve_field_seat(lm, cmd->field_id_str, cmd->player_id_str, &is_unite_fid);
            if (sh_phase_is_combat(lm->phase)) {
                /* In normal SH_PHASE_COMBAT live fields have fieldId "n:<pid>"; during UNITE/BOSS n:<pid> is invalid */
                if (lm->phase != SH_PHASE_COMBAT || target < 0 || !lm_battle_of_seat(lm, target)) {
                    return SH_LIVE_ERR_BAD_TARGET;
                }
            } else if (target < 0 || !seat_alive(lm, target)) {
                return SH_LIVE_ERR_BAD_TARGET;
            }
        } else if (cmd->field_id_str[0] != '\0' || cmd->player_id_str[0] != '\0') {
            int32_t resolved = sh_live_match_resolve_field_seat(lm, cmd->field_id_str, cmd->player_id_str, &is_unite_fid);
            if (resolved >= 0) target = resolved;
        }
        if (target < 0 || target >= lm->match.num_players) return SH_LIVE_ERR_INVALID_SEAT;
        ls->watch_seat = target;
        if (!is_unite_fid) {
            ls->watch_pref_seat = (target != seat) ? target : -1;
        }
        if (!sh_phase_is_combat(lm->phase) && target != seat) {
            lm->seat_follow_field_pending_mask |= (UINT32_C(1) << (uint32_t)seat);
        }
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        mark_dirty_seat(lm, seat, false);
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_SET_SPEED) {
        int32_t spd = cmd->value;
        if (spd != 1 && spd != 2 && spd != 4) return SH_LIVE_ERR_INVALID_ARG;
        lm->combat_speed = spd;
        ls->speed_vote = (spd > 1);
        sh_wire_tracker_set_speed(&lm->wire, (double)spd, lm->cfg.snap_hz);
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        lm->dirty_public = true;
        lm->seq++;
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_SPEED_VOTE) {
        bool next_vote = (cmd->value < 0) ? !ls->speed_vote : (cmd->value != 0);
        ls->speed_vote = next_vote;
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        lm->dirty_public = true;
        lm->seq++;
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_PEEK) {
        lm->seat_peek_open[seat] = (cmd->value != 0);
        if (lm->seat_peek_open[seat]) {
            lm->seat_peek_pending_mask |= (UINT32_C(1) << (uint32_t)seat);
        }
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_SIM) {
        if (cmd->value >= 0) {
            lm->seat_local_sim[seat] = (cmd->value != 0);
        }
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_PAUSE) {
        if (lm->match.num_players > 1 || !sh_phase_is_combat(lm->phase)) {
            return SH_LIVE_ERR_WRONG_PHASE;
        }
        bool was_paused = lm->paused;
        lm->paused = (cmd->value < 0) ? !lm->paused : (cmd->value != 0);
        if (!was_paused && lm->paused) {
            lm->paused_at_ms = now_ms;
        } else if (was_paused && !lm->paused) {
            if (lm->paused_at_ms > 0 && now_ms > lm->paused_at_ms) {
                int64_t delta = now_ms - lm->paused_at_ms;
                if (lm->phase_deadline_ms > 0) lm->phase_deadline_ms += delta;
                if (lm->boss_overtime_at_ms > 0) lm->boss_overtime_at_ms += delta;
            }
            lm->paused_at_ms = 0;
        }
        lm->last_tick_ms = now_ms;
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        lm->dirty_public = true;
        lm->seq++;
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_AUTOPLAY) {
        ls->autoplay = (cmd->value < 0) ? !ls->autoplay : (cmd->value != 0);
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        mark_dirty_seat(lm, seat, true);
        if (ls->autoplay) {
            sh_live_match_run_bots(lm, now_ms);
        }
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_EMOTE) {
        if (cmd->str_id[0] != '\0') {
            lm->pending_emote_seat = seat;
            copy_str_bounded(lm->pending_emote_id, sizeof(lm->pending_emote_id), cmd->str_id);
        }
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_BAND_FOCUS) {
        if (lm->phase != SH_PHASE_BAND_DRAFT) return SH_LIVE_ERR_WRONG_PHASE;
        copy_str_bounded(lm->seat_band_focus[seat], sizeof(lm->seat_band_focus[seat]), cmd->str_id);
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        mark_dirty_seat(lm, seat, true);
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_BAND_HOLD) {
        if (lm->phase != SH_PHASE_BAND_DRAFT || !live_is_free_draft(lm)) {
            return SH_LIVE_ERR_WRONG_PHASE;
        }
        if (ls->band_id >= 0) return SH_LIVE_ERR_WRONG_PHASE;
        if (!cmd->str_id[0]) return SH_LIVE_ERR_BAD_SLOT;
        if (lm->rules_catalog && sh_rules_find_band(lm->rules_catalog, cmd->str_id) < 0) {
            return SH_LIVE_ERR_BAD_SLOT;
        }
        if (live_band_taken(lm, cmd->str_id, seat)) {
            return SH_LIVE_ERR_BAD_SLOT;
        }
        copy_str_bounded(lm->seat_band_hold[seat], sizeof(lm->seat_band_hold[seat]), cmd->str_id);
        copy_str_bounded(lm->seat_band_focus[seat], sizeof(lm->seat_band_focus[seat]), cmd->str_id);
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        mark_dirty_seat(lm, seat, true);
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_BAND_CANCEL) {
        if (lm->phase != SH_PHASE_BAND_DRAFT || !live_is_free_draft(lm)) {
            return SH_LIVE_ERR_WRONG_PHASE;
        }
        if (ls->band_id >= 0) return SH_LIVE_ERR_WRONG_PHASE;
        if (lm->seat_band_hold[seat][0] != '\0') {
            lm->seat_band_hold[seat][0] = '\0';
            mark_dirty_seat(lm, seat, true);
        }
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_BAND_LOCK) {
        if (lm->phase != SH_PHASE_BAND_DRAFT || !live_is_free_draft(lm)) {
            return SH_LIVE_ERR_WRONG_PHASE;
        }
        if (ls->band_id >= 0) return SH_LIVE_ERR_WRONG_PHASE;
        if (!lm->seat_band_hold[seat][0]) return SH_LIVE_ERR_BAD_SLOT;
        if (live_band_taken(lm, lm->seat_band_hold[seat], seat)) {
            return SH_LIVE_ERR_BAD_SLOT;
        }
        char locked_id[SH_LIVE_ID_MAX];
        copy_str_bounded(locked_id, sizeof(locked_id), lm->seat_band_hold[seat]);
        lm->seat_band_hold[seat][0] = '\0';
        apply_seat_band(lm, seat, 0, locked_id);
        p->ready = 1;
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        mark_dirty_seat(lm, seat, true);
        if (all_alive_humans_picked_band(lm)) {
            sh_live_match_run_bots(lm, now_ms);
            if (all_alive_seats_picked_band(lm)) {
                finish_band_draft_transition(lm, now_ms);
            }
        }
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_BAND_SKIP) {
        if (lm->phase != SH_PHASE_BAND_DRAFT) return SH_LIVE_ERR_WRONG_PHASE;
        if (lm->match.num_players <= 1 || live_is_free_draft(lm)) {
            return SH_LIVE_ERR_WRONG_PHASE;
        }
        if (lm_draft_current_turn(lm) != seat || lm->draft_skips_left[seat] <= 0) {
            return SH_LIVE_ERR_WRONG_PHASE;
        }
        lm->draft_skips_left[seat]--;
        /* Move seat to end of draft_order */
        int32_t pos = -1;
        for (int32_t i = 0; i < lm->draft_order_count; i++) {
            if (lm->draft_order[i] == seat) { pos = i; break; }
        }
        if (pos >= 0 && pos + 1 < lm->draft_order_count) {
            for (int32_t i = pos; i + 1 < lm->draft_order_count; i++) {
                lm->draft_order[i] = lm->draft_order[i + 1];
            }
            lm->draft_order[lm->draft_order_count - 1] = seat;
        }
        if (!live_is_solo_untimed(lm)) {
            lm->phase_deadline_ms = now_ms + lm->cfg.band_draft_ms;
            lm->draft_turn_deadline_ms = lm->phase_deadline_ms;
        }
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        mark_dirty_seat(lm, seat, true);
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_BOND_PLAN) {
        if (lm->phase == SH_PHASE_RESULT || lm->phase == SH_PHASE_ENDED) {
            return SH_LIVE_ERR_WRONG_PHASE;
        }
        char new_main[SH_LIVE_ID_MAX];
        copy_str_bounded(new_main, sizeof(new_main), cmd->str_id);
        char new_sub[4][SH_LIVE_ID_MAX];
        int32_t new_sub_cnt = 0;
        if (cmd->has_sub_ids) {
            for (int32_t i = 0; i < cmd->sub_id_count && i < 4; i++) {
                if (!cmd->sub_ids[i][0]) continue;
                if (new_main[0] && strcmp(cmd->sub_ids[i], new_main) == 0) continue;
                bool dup = false;
                for (int32_t j = 0; j < new_sub_cnt; j++) {
                    if (strcmp(new_sub[j], cmd->sub_ids[i]) == 0) { dup = true; break; }
                }
                if (!dup) copy_str_bounded(new_sub[new_sub_cnt++], SH_LIVE_ID_MAX, cmd->sub_ids[i]);
            }
        } else {
            for (int32_t i = 0; i < lm->seat_bond_plan_sub_cnt[seat] && i < 4; i++) {
                if (new_main[0] && strcmp(lm->seat_bond_plan_sub[seat][i], new_main) == 0) continue;
                copy_str_bounded(new_sub[new_sub_cnt++], SH_LIVE_ID_MAX, lm->seat_bond_plan_sub[seat][i]);
            }
        }
        bool changed = (strcmp(lm->seat_bond_plan[seat], new_main) != 0) ||
                       (lm->seat_bond_plan_sub_cnt[seat] != new_sub_cnt);
        for (int32_t i = 0; !changed && i < new_sub_cnt; i++) {
            if (strcmp(lm->seat_bond_plan_sub[seat][i], new_sub[i]) != 0) changed = true;
        }
        copy_str_bounded(lm->seat_bond_plan[seat], sizeof(lm->seat_bond_plan[seat]), new_main);
        lm->seat_bond_plan_sub_cnt[seat] = new_sub_cnt;
        for (int32_t i = 0; i < new_sub_cnt; i++) {
            copy_str_bounded(lm->seat_bond_plan_sub[seat][i], SH_LIVE_ID_MAX, new_sub[i]);
        }
        if (changed && lm->phase != SH_PHASE_INFO_CHECK && lm->phase != SH_PHASE_BAND_DRAFT) {
            lm->pending_bond_plan_seat = seat;
        }
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        if (changed) mark_dirty_seat(lm, seat, true);
        return SH_LIVE_OK;
    }

    if (cmd->type == SH_CMD_LEAVE) {
        ls->left = true;
        ls->connected = false;
        if (ls->eliminated_round == 0) ls->eliminated_round = lm->round;
        p->eliminated = 1;
        p->ready = 1;
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        mark_dirty_seat(lm, seat, true);
        bool had_human = false, any_human_in = false;
        for (int32_t hs = 0; hs < lm->match.num_players; hs++) {
            if (!lm->match.players[hs].is_bot) {
                had_human = true;
                if (!lm->seats[hs].left) any_human_in = true;
            }
        }
        if ((count_alive_seats(lm) == 0 || (had_human && !any_human_in)) &&
            lm->phase != SH_PHASE_RESULT && lm->phase != SH_PHASE_ENDED) {
            lm->victory = false;
            enter_phase(lm, SH_PHASE_RESULT, now_ms);
        } else if (lm->phase == SH_PHASE_PREP && all_alive_humans_ready(lm)) {
            sh_live_match_run_bots(lm, now_ms);
            start_combat_phase(lm, now_ms);
        }
        return SH_LIVE_OK;
    }

    if (p->eliminated || ls->left) return SH_LIVE_ERR_ELIMINATED;

    switch (cmd->type) {
        case SH_CMD_PICK_BAND: {
            if (lm->phase != SH_PHASE_BAND_DRAFT && lm->phase != SH_PHASE_INFO_CHECK) {
                return SH_LIVE_ERR_WRONG_PHASE;
            }
            if (ls->band_id >= 0) return SH_LIVE_ERR_WRONG_PHASE;
            if (lm->phase == SH_PHASE_BAND_DRAFT && !live_is_free_draft(lm) && lm->match.num_players <= 4) {
                int32_t turn_s = lm_draft_current_turn(lm);
                if (turn_s >= 0 && turn_s != seat && !lm->match.players[turn_s].is_bot) {
                    return SH_LIVE_ERR_WRONG_PHASE;
                }
            }
            bool has_rules_band = (cmd->str_id[0] != '\0' && lm->rules_catalog &&
                                   sh_rules_find_band(lm->rules_catalog, cmd->str_id) >= 0);
            if (!has_rules_band && (cmd->slot < 0 || cmd->slot >= lm->cfg.num_bands)) {
                return SH_LIVE_ERR_BAD_SLOT;
            }
            if (cmd->str_id[0] && live_band_taken(lm, cmd->str_id, seat)) {
                return SH_LIVE_ERR_BAD_SLOT;
            }
            lm->seat_band_hold[seat][0] = '\0';
            apply_seat_band(lm, seat, cmd->slot >= 0 ? cmd->slot : 0,
                            cmd->str_id[0] ? cmd->str_id : NULL);
            p->ready = 1;
            if (!live_is_solo_untimed(lm) && !live_is_free_draft(lm)) {
                lm->phase_deadline_ms = now_ms + lm->cfg.band_draft_ms;
                lm->draft_turn_deadline_ms = lm->phase_deadline_ms;
            }
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            if (lm->phase == SH_PHASE_BAND_DRAFT && all_alive_humans_picked_band(lm)) {
                sh_live_match_run_bots(lm, now_ms);
                if (all_alive_seats_picked_band(lm)) {
                    finish_band_draft_transition(lm, now_ms);
                }
            }
            return SH_LIVE_OK;
        }

        case SH_CMD_PICK_SP: {
            if (lm->phase != SH_PHASE_SP_DRAFT) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t card_idx = cmd->slot;
            if (card_idx < 0 && cmd->str_id[0] != '\0' && lm->rules_rt && lm->rules_rt->sp.active) {
                for (int32_t k = 0; k < lm->rules_rt->sp.card_count; k++) {
                    if (strcmp(lm->rules_rt->sp.cards[k].id, cmd->str_id) == 0) {
                        card_idx = k;
                        break;
                    }
                }
            }
            ShLiveErr sperr = live_sp_pick_card(lm, seat, card_idx);
            if (sperr != SH_LIVE_OK) return sperr;
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            if (all_alive_humans_picked_sp(lm)) {
                sh_live_match_run_bots(lm, now_ms);
                if (all_alive_seats_picked_sp(lm)) {
                    enter_phase(lm, lm->data_store ? SH_PHASE_PREP : SH_PHASE_ROUND_START, now_ms);
                }
            }
            return SH_LIVE_OK;
        }

        case SH_CMD_PICK_CHOICE: {
            if (lm->phase == SH_PHASE_SP_DRAFT) {
                int32_t card_idx = cmd->slot;
                if (lm->rules_rt && lm->rules_rt->sp.active) {
                    if (card_idx < 0 && cmd->str_id[0] != '\0') {
                        for (int32_t k = 0; k < lm->rules_rt->sp.card_count; k++) {
                            if (strcmp(lm->rules_rt->sp.cards[k].id, cmd->str_id) == 0) {
                                card_idx = k;
                                break;
                            }
                        }
                    }
                    if (card_idx >= lm->rules_rt->sp.card_count && lm->rules_rt->sp.card_count > 0) {
                        card_idx = card_idx % lm->rules_rt->sp.card_count;
                    }
                }
                ShLiveErr sperr = live_sp_pick_card(lm, seat, card_idx);
                if (sperr != SH_LIVE_OK) return sperr;
                if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
                mark_dirty_seat(lm, seat, true);
                if (all_alive_humans_picked_sp(lm)) {
                    sh_live_match_run_bots(lm, now_ms);
                    if (all_alive_seats_picked_sp(lm)) {
                        enter_phase(lm, lm->data_store ? SH_PHASE_PREP : SH_PHASE_ROUND_START, now_ms);
                    }
                }
                return SH_LIVE_OK;
            }
            if (lm->phase == SH_PHASE_PREP && lm->rules_rt &&
                lm->rules_rt->seats[seat].personal_choice.active) {
                ShMatchErr merr = sh_sp_pick_personal_choice(
                    lm->rules_rt, seat, cmd->slot, cmd->str_id[0] ? cmd->str_id : NULL);
                if (merr != SH_MATCH_OK) return map_match_err(merr);
                if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
                mark_dirty_seat(lm, seat, true);
                return SH_LIVE_OK;
            }
            if (lm->phase != SH_PHASE_INFO_CHECK && lm->phase != SH_PHASE_BAND_DRAFT &&
                lm->phase != SH_PHASE_PREP) {
                return SH_LIVE_ERR_WRONG_PHASE;
            }
            if (cmd->slot < 0) return SH_LIVE_ERR_BAD_SLOT;
            ls->choice_id = cmd->slot;
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_BAND_CMD: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            if (!lm->rules_rt) return SH_LIVE_ERR_BAD_TARGET;
            ShBandCommandTarget tgt;
            memset(&tgt, 0, sizeof(tgt));
            tgt.uid = cmd->uid;
            tgt.slot = cmd->slot;
            tgt.row = cmd->r;
            tgt.col = cmd->c;
            int32_t gold_before = p->gold;
            ShMatchErr merr = sh_band_use_command(
                lm->rules_rt, seat, cmd->str_id[0] ? cmd->str_id : NULL, &tgt);
            if (merr != SH_MATCH_OK) return map_match_err(merr);
            if (gold_before > p->gold) ls->gold_spent += (gold_before - p->gold);
            sync_seat_bonds(lm, seat);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_SHOP_REFRESH: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            /* Manual refresh ALWAYS unfreezes the shop and rolls fresh cards (official economy.js:299-302) */
            p->shop_frozen = 0;
            for (int32_t i = 0; i < SH_MATCH_SHOP_SLOTS; i++) {
                p->shop[i].locked = 0;
            }
            int32_t gold_before = p->gold;
            ShMatchErr err = sh_match_shop_refresh(&lm->match, seat, false, false);
            if (err != SH_MATCH_OK) return map_match_err(err);
            lm_inject_diy_into_shop(lm, seat);
            ls->afk_acted_this_prep = true;
            ls->refreshes++;
            int32_t spent = (gold_before > p->gold) ? (gold_before - p->gold) : 0;
            ls->gold_spent += spent;
            if (lm->rules_rt) {
                ShRuleEvent rev;
                memset(&rev, 0, sizeof(rev));
                rev.round = lm->round;
                sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_REFRESH, &rev);
                if (spent > 0) {
                    ShRuleEvent sev;
                    memset(&sev, 0, sizeof(sev));
                    sev.round = lm->round;
                    sev.amount = spent;
                    sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_SPEND, &sev);
                }
            }
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, false);
            return SH_LIVE_OK;
        }

        case SH_CMD_SHOP_BUY: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t gold_before = p->gold;
            int32_t elites_before = count_elite_units_p(p);
            uint8_t bought_kind = SH_PIECE_EMPTY;
            int16_t bought_def = -1;
            if (cmd->slot >= 0 && cmd->slot < SH_MATCH_SHOP_SLOTS) {
                bought_kind = (p->shop[cmd->slot].kind == SH_SLOT_ITEM) ? SH_PIECE_ITEM : SH_PIECE_CHESS;
                bought_def = p->shop[cmd->slot].chess_idx;
            }
            ShMatchErr err = sh_match_shop_buy(&lm->match, seat, cmd->slot);
            if (err != SH_MATCH_OK) return map_match_err(err);
            ls->afk_acted_this_prep = true;
            int32_t diy_k = (bought_kind == SH_PIECE_CHESS) ? lm_diy_stock_idx_for_chess(lm, seat, bought_def) : -1;
            if (diy_k >= 0 && ls->diy_stock_left[diy_k] > 0) {
                ls->diy_stock_left[diy_k]--;
            }
            int32_t spent = (gold_before > p->gold) ? (gold_before - p->gold) : 0;
            ls->gold_spent += spent;
            bool merged = (count_elite_units_p(p) > elites_before);
            if (merged) {
                ls->merges++;
                char tmsg[192];
                snprintf(tmsg, sizeof(tmsg), "%s 晋升了一名精锐干员", lm->player_names[seat]);
                lm_push_ticker(lm, "GOLDEN_CHAR", 2, lm->player_ids[seat], tmsg);
            }
            if (lm->rules_rt) {
                ShRuleEvent bev;
                memset(&bev, 0, sizeof(bev));
                bev.round = lm->round;
                bev.kind = bought_kind;
                bev.def_idx = bought_def;
                bev.slot_idx = cmd->slot;
                bev.piece_uid = lm->match.next_uid;
                sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_BUY, &bev);
                if (spent > 0) {
                    ShRuleEvent sev;
                    memset(&sev, 0, sizeof(sev));
                    sev.round = lm->round;
                    sev.amount = spent;
                    sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_SPEND, &sev);
                }
                sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_GAIN, &bev);
                if (merged) {
                    sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_MERGE, &bev);
                    if (!p->is_bot) {
                        queue_human_merge_reward_offer(lm, seat);
                    }
                }
                sync_seat_bonds(lm, seat);
            }
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            if ((lm->cfg.exp_flags & SH_EXP_DISABLE_SHARED) == 0u) {
                lm_mark_pool_peers_dirty(lm, seat);
            }
            return SH_LIVE_OK;
        }

        case SH_CMD_SHOP_LOCK: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            if (cmd->slot >= 0 && cmd->slot < SH_MATCH_SHOP_SLOTS) {
                ShShopSlot *sl = &p->shop[cmd->slot];
                if (sl->kind == SH_SLOT_EMPTY) return SH_LIVE_ERR_BAD_SLOT;
                sl->locked = (cmd->value < 0) ? (uint8_t)(sl->locked ? 0 : 1)
                                              : (uint8_t)(cmd->value ? 1 : 0);
            } else {
                uint8_t next_f = (cmd->value < 0) ? (uint8_t)(p->shop_frozen ? 0 : 1)
                                                  : (uint8_t)(cmd->value ? 1 : 0);
                p->shop_frozen = next_f;
                for (int32_t i = 0; i < SH_MATCH_SHOP_SLOTS; i++) {
                    if (p->shop[i].kind != SH_SLOT_EMPTY && !p->shop[i].bought) {
                        p->shop[i].locked = next_f;
                    }
                }
            }
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, false);
            return SH_LIVE_OK;
        }

        case SH_CMD_SELL: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t sell_area = -1;
            const ShMatchUnit *pre_u = find_seat_unit(p, cmd->uid, &sell_area);
            uint8_t sold_kind = pre_u ? pre_u->kind : SH_PIECE_CHESS;
            int16_t sold_def = pre_u ? pre_u->chess_idx : -1;
            int32_t sold_copies = (pre_u && pre_u->star >= 2) ? 3 : 1;
            int32_t gold_before = p->gold;

            ShMatchErr err = sh_match_sell(&lm->match, seat, cmd->uid);
            if (err == SH_MATCH_OK) {
                ls->afk_acted_this_prep = true;
                int32_t diy_k = (sold_kind == SH_PIECE_CHESS) ? lm_diy_stock_idx_for_chess(lm, seat, sold_def) : -1;
                if (diy_k >= 0) {
                    ls->diy_stock_left[diy_k] += sold_copies;
                    if (ls->diy_stock_left[diy_k] > ls->diy_stock_cap[diy_k]) {
                        ls->diy_stock_left[diy_k] = ls->diy_stock_cap[diy_k];
                    }
                } else if ((lm->cfg.exp_flags & SH_EXP_DISABLE_SHARED) == 0u) {
                    lm_mark_pool_peers_dirty(lm, seat);
                }
            }
            if (err == SH_MATCH_ERR_BAD_TARGET) {
                /* Also support selling unequipped item pieces in hand/bench */
                int32_t area = -1;
                ShMatchUnit *it = find_seat_unit(p, cmd->uid, &area);
                if (it && it->kind == SH_PIECE_ITEM && area != 0) {
                    int16_t iid = it->chess_idx;
                    char itmp[32];
                    const char *iid_s = resolve_item_id_str(lm, iid, itmp);
                    clear_match_unit_slot(it);
                    ShSharedItemPool *ipool = sh_match_item_pool_for(&lm->match, seat);
                    if (iid >= 0 && ipool && iid < ipool->num_items) {
                        sh_item_pool_on_remove(ipool, iid);
                    }
                    p->gold += 1;
                    if (lm->rules_rt) {
                        if (iid_s && iid_s[0]) {
                            (void)sh_item_meta_on_destroy(lm->rules_rt, seat, iid_s, cmd->uid, true);
                        }
                        ShRuleEvent sev;
                        memset(&sev, 0, sizeof(sev));
                        sev.round = lm->round;
                        sev.kind = SH_PIECE_ITEM;
                        sev.def_idx = iid;
                        sev.piece_uid = cmd->uid;
                        sev.gain = 1;
                        sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_SOLD, &sev);
                        sync_seat_bonds(lm, seat);
                    }
                    if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
                    mark_dirty_seat(lm, seat, true);
                    return SH_LIVE_OK;
                }
            }
            if (err != SH_MATCH_OK) return map_match_err(err);
            if (lm->rules_rt) {
                int32_t gain = p->gold - gold_before;
                ShRuleEvent sev;
                memset(&sev, 0, sizeof(sev));
                sev.round = lm->round;
                sev.kind = sold_kind;
                sev.def_idx = sold_def;
                sev.piece_uid = cmd->uid;
                sev.gain = gain;
                sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_SOLD, &sev);
                if (sev.gain != gain) {
                    p->gold += (sev.gain - gain);
                }
                sync_seat_bonds(lm, seat);
            }
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            if ((lm->cfg.exp_flags & SH_EXP_DISABLE_SHARED) == 0u) {
                lm_mark_pool_peers_dirty(lm, seat);
            }
            return SH_LIVE_OK;
        }

        case SH_CMD_BUY_XP: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t gold_before = p->gold;
            int32_t lvl_before = p->level;
            ShMatchErr err = sh_match_buy_xp(&lm->match, seat);
            if (err != SH_MATCH_OK) return map_match_err(err);
            ls->afk_acted_this_prep = true;
            if (p->level >= 6 && lvl_before < 6) {
                char smsg[192];
                snprintf(smsg, sizeof(smsg), "%s 将补给站升至 6 级", lm->player_names[seat]);
                lm_push_ticker(lm, "SHOP_LEVEL", 2, lm->player_ids[seat], smsg);
            }
            int32_t spent = (gold_before > p->gold) ? (gold_before - p->gold) : 0;
            ls->gold_spent += spent;
            if (lm->rules_rt) {
                if (spent > 0) {
                    ShRuleEvent sev;
                    memset(&sev, 0, sizeof(sev));
                    sev.round = lm->round;
                    sev.amount = spent;
                    sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_SPEND, &sev);
                }
                if (p->level > lvl_before) {
                    ShRuleEvent lev;
                    memset(&lev, 0, sizeof(lev));
                    lev.round = lm->round;
                    lev.level = p->level;
                    sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_LEVEL_UP, &lev);
                }
            }
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_PLACE_UNIT: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t pa = -1;
            const ShMatchUnit *pu = find_seat_unit(p, cmd->uid, &pa);
            if (pu && pu->kind == SH_PIECE_CHESS &&
                !validate_board_tile_placement(lm, pu->chess_idx, cmd->r, cmd->c)) {
                return SH_LIVE_ERR_ILLEGAL_TILE;
            }
            ShMatchErr err = sh_match_place_unit(&lm->match, seat, cmd->uid,
                                                 cmd->r, cmd->c, cmd->dir);
            if (err != SH_MATCH_OK) return map_match_err(err);
            sync_seat_bonds(lm, seat);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_MOVE_UNIT: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t src_area = -1;
            ShMatchUnit *src = find_seat_unit(p, cmd->uid, &src_area);
            if (!src) return SH_LIVE_ERR_BAD_TARGET;

            if (cmd->to_area == 2) {
                /* Move to hand (optional target slot idx 0..9) */
                int32_t dst_idx = (cmd->to_idx >= 0 && cmd->to_idx < 10 && cmd->to_idx < SH_MATCH_HAND_SLOTS)
                                      ? cmd->to_idx
                                      : find_free_hand_slot(p);
                if (dst_idx < 0) return SH_LIVE_ERR_HAND_FULL;

                if (src_area == 1) {
                    int32_t src_idx = (int32_t)(src - p->hand);
                    if (src_idx != dst_idx) {
                        ShMatchUnit tmp = p->hand[dst_idx];
                        p->hand[dst_idx] = p->hand[src_idx];
                        p->hand[src_idx] = tmp;
                    }
                } else if (src_area == 0) {
                    if (!p->hand[dst_idx].active) {
                        p->hand[dst_idx] = *src;
                        p->hand[dst_idx].r = -1;
                        p->hand[dst_idx].c = -1;
                        p->hand[dst_idx].active = 1;
                        clear_match_unit_slot(src);
                    } else if (p->hand[dst_idx].kind == SH_PIECE_CHESS) {
                        int32_t br = src->r;
                        int32_t bc = src->c;
                        uint8_t bdir = src->dir;
                        if (!validate_board_tile_placement(lm, p->hand[dst_idx].chess_idx, br, bc)) {
                            return SH_LIVE_ERR_ILLEGAL_TILE;
                        }
                        ShMatchUnit h_copy = p->hand[dst_idx];
                        p->hand[dst_idx] = *src;
                        p->hand[dst_idx].r = -1;
                        p->hand[dst_idx].c = -1;
                        p->hand[dst_idx].active = 1;
                        *src = h_copy;
                        src->r = (int8_t)br;
                        src->c = (int8_t)bc;
                        src->dir = bdir;
                        src->active = 1;
                    } else {
                        int32_t free_i = find_free_hand_slot(p);
                        if (free_i < 0) return SH_LIVE_ERR_HAND_FULL;
                        p->hand[free_i] = *src;
                        p->hand[free_i].r = -1;
                        p->hand[free_i].c = -1;
                        p->hand[free_i].active = 1;
                        clear_match_unit_slot(src);
                    }
                } else {
                    if (!p->hand[dst_idx].active) {
                        p->hand[dst_idx] = *src;
                        p->hand[dst_idx].r = -1;
                        p->hand[dst_idx].c = -1;
                        p->hand[dst_idx].active = 1;
                        clear_match_unit_slot(src);
                    } else {
                        ShMatchUnit tmp = p->hand[dst_idx];
                        p->hand[dst_idx] = *src;
                        p->hand[dst_idx].r = -1;
                        p->hand[dst_idx].c = -1;
                        p->hand[dst_idx].active = 1;
                        *src = tmp;
                    }
                }
                sync_seat_bonds(lm, seat);
                if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
                mark_dirty_seat(lm, seat, true);
                return SH_LIVE_OK;
            }

            if (cmd->to_area == 3) {
                /* Move to temp/bench (5 slots: 0..4) */
                int32_t dst_idx = -1;
                if (cmd->to_idx >= 0 && cmd->to_idx < 5 && cmd->to_idx < SH_MATCH_BENCH_SLOTS) {
                    dst_idx = cmd->to_idx;
                } else {
                    for (int32_t bi = 0; bi < 5 && bi < SH_MATCH_BENCH_SLOTS; bi++) {
                        if (!p->bench[bi].active) { dst_idx = bi; break; }
                    }
                }
                if (dst_idx < 0) return SH_LIVE_ERR_HAND_FULL;

                if (src_area == 2) {
                    int32_t src_idx = (int32_t)(src - p->bench);
                    if (src_idx != dst_idx) {
                        ShMatchUnit tmp = p->bench[dst_idx];
                        p->bench[dst_idx] = p->bench[src_idx];
                        p->bench[src_idx] = tmp;
                    }
                } else if (src_area == 0) {
                    if (!p->bench[dst_idx].active) {
                        p->bench[dst_idx] = *src;
                        p->bench[dst_idx].r = -1;
                        p->bench[dst_idx].c = -1;
                        p->bench[dst_idx].active = 1;
                        clear_match_unit_slot(src);
                    } else if (p->bench[dst_idx].kind == SH_PIECE_CHESS) {
                        int32_t br = src->r;
                        int32_t bc = src->c;
                        uint8_t bdir = src->dir;
                        if (!validate_board_tile_placement(lm, p->bench[dst_idx].chess_idx, br, bc)) {
                            return SH_LIVE_ERR_ILLEGAL_TILE;
                        }
                        ShMatchUnit b_copy = p->bench[dst_idx];
                        p->bench[dst_idx] = *src;
                        p->bench[dst_idx].r = -1;
                        p->bench[dst_idx].c = -1;
                        p->bench[dst_idx].active = 1;
                        *src = b_copy;
                        src->r = (int8_t)br;
                        src->c = (int8_t)bc;
                        src->dir = bdir;
                        src->active = 1;
                    } else {
                        return SH_LIVE_ERR_HAND_FULL;
                    }
                } else {
                    ShMatchUnit tmp = p->bench[dst_idx];
                    p->bench[dst_idx] = *src;
                    p->bench[dst_idx].r = -1;
                    p->bench[dst_idx].c = -1;
                    p->bench[dst_idx].active = 1;
                    if (tmp.active) {
                        *src = tmp;
                    } else {
                        clear_match_unit_slot(src);
                    }
                }
                sync_seat_bonds(lm, seat);
                if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
                mark_dirty_seat(lm, seat, true);
                return SH_LIVE_OK;
            }

            if (cmd->r >= 0 && cmd->c >= 0 && src->kind == SH_PIECE_CHESS) {
                if (!validate_board_tile_placement(lm, src->chess_idx, cmd->r, cmd->c)) {
                    return SH_LIVE_ERR_ILLEGAL_TILE;
                }
                /* If swapping onto another board chess unit, verify the displaced unit is legal on src's tile! */
                if (src_area == 0 && (src->r != cmd->r || src->c != cmd->c)) {
                    for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
                        const ShMatchUnit *occ = &p->board[bi];
                        if (occ->active && occ->uid != src->uid && occ->r == cmd->r && occ->c == cmd->c) {
                            if (occ->kind == SH_PIECE_CHESS &&
                                !validate_board_tile_placement(lm, occ->chess_idx, src->r, src->c)) {
                                return SH_LIVE_ERR_ILLEGAL_TILE;
                            }
                            break;
                        }
                    }
                }
            }
            ShMatchErr err;
            if (src_area != 0 && cmd->r >= 0 && cmd->c >= 0) {
                err = sh_match_place_unit(&lm->match, seat, cmd->uid,
                                          cmd->r, cmd->c, cmd->dir);
            } else {
                err = sh_match_move_unit(&lm->match, seat, cmd->uid,
                                         cmd->r, cmd->c, cmd->dir);
            }
            if (err != SH_MATCH_OK) return map_match_err(err);
            sync_seat_bonds(lm, seat);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_RECALL_UNIT: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            ShMatchErr err = sh_match_move_unit(&lm->match, seat, cmd->uid,
                                                -1, -1, SH_DIR_RIGHT);
            if (err != SH_MATCH_OK) return map_match_err(err);
            sync_seat_bonds(lm, seat);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_EQUIP_ITEM: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            ShLiveErr err = equip_item_impl(lm, seat, cmd->uid, cmd->target_uid, cmd->replace_uid);
            if (err != SH_LIVE_OK) return err;
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_UNEQUIP: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            if (lm->data_store != NULL && !lm->is_test) return SH_LIVE_ERR_WRONG_PHASE;
            ShMatchUnit *holder = NULL;
            int32_t eq_slot = -1;
            ShMatchUnit *arrays[3] = { p->board, p->hand, p->bench };
            int32_t caps[3] = { SH_MATCH_BOARD_SLOTS, SH_MATCH_HAND_SLOTS, SH_MATCH_BENCH_SLOTS };
            for (int32_t a = 0; a < 3 && !holder; a++) {
                for (int32_t i = 0; i < caps[a] && !holder; i++) {
                    ShMatchUnit *u = &arrays[a][i];
                    if (!u->active || u->kind != SH_PIECE_CHESS) continue;
                    for (int32_t k = 0; k < u->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
                        uint32_t synth_uid = SH_EQUIP_UID_BASE + u->uid * 10u + (uint32_t)(k + 1);
                        uint32_t legacy_uid = u->uid * 10u + (uint32_t)(k + 1);
                        if (synth_uid == cmd->uid || legacy_uid == cmd->uid) {
                            holder = u;
                            eq_slot = k;
                            break;
                        }
                    }
                }
            }
            if (!holder || eq_slot < 0) return SH_LIVE_ERR_BAD_TARGET;
            ShMatchUnit *dst = NULL;
            int32_t hfree = find_free_hand_slot(p);
            if (hfree >= 0) {
                dst = &p->hand[hfree];
            } else {
                for (int32_t bi = 0; bi < 5 && bi < SH_MATCH_BENCH_SLOTS; bi++) {
                    if (!p->bench[bi].active) { dst = &p->bench[bi]; break; }
                }
            }
            if (!dst) return SH_LIVE_ERR_HAND_FULL;
            int16_t item_idx = holder->items[eq_slot];
            for (int32_t k = eq_slot; k + 1 < holder->item_count && k + 1 < SH_MATCH_MAX_EQUIP; k++) {
                holder->items[k] = holder->items[k + 1];
            }
            holder->item_count--;
            holder->items[holder->item_count] = -1;
            clear_match_unit_slot(dst);
            dst->active = 1;
            dst->kind = SH_PIECE_ITEM;
            dst->uid = ++lm->match.next_uid;
            dst->chess_idx = item_idx;
            dst->star = 1;
            sync_seat_bonds(lm, seat);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_DESTROY: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t area = -1;
            ShMatchUnit *u = find_seat_unit(p, cmd->uid, &area);
            if (u) {
                if (u->kind == SH_PIECE_ITEM) {
                    int16_t iid = u->chess_idx;
                    char itmp[32];
                    const char *iid_s = resolve_item_id_str(lm, iid, itmp);
                    clear_match_unit_slot(u);
                    ShSharedItemPool *ipool = sh_match_item_pool_for(&lm->match, seat);
                    if (iid >= 0 && ipool && iid < ipool->num_items) {
                        sh_item_pool_on_remove(ipool, iid);
                    }
                    if (lm->rules_rt && iid_s && iid_s[0]) {
                        (void)sh_item_meta_on_destroy(lm->rules_rt, seat, iid_s, cmd->uid, true);
                    }
                } else if (u->kind == SH_PIECE_CHESS) {
                    if (u->chess_idx >= 0 && u->pool_copies > 0) {
                        sh_shared_pool_give(sh_match_pool_for(&lm->match, seat), u->chess_idx, u->pool_copies);
                    }
                    ShSharedItemPool *ipool = sh_match_item_pool_for(&lm->match, seat);
                    for (int32_t k = 0; k < u->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
                        if (u->items[k] >= 0 && ipool && u->items[k] < ipool->num_items) {
                            sh_item_pool_on_remove(ipool, u->items[k]);
                        }
                    }
                    clear_match_unit_slot(u);
                }
                sync_seat_bonds(lm, seat);
                if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
                mark_dirty_seat(lm, seat, true);
                return SH_LIVE_OK;
            }
            /* Also allow destroying an equipped item by its synthetic uid */
            ShMatchUnit *arrays[3] = { p->board, p->hand, p->bench };
            int32_t caps[3] = { SH_MATCH_BOARD_SLOTS, SH_MATCH_HAND_SLOTS, SH_MATCH_BENCH_SLOTS };
            for (int32_t a = 0; a < 3; a++) {
                for (int32_t i = 0; i < caps[a]; i++) {
                    ShMatchUnit *hu = &arrays[a][i];
                    if (!hu->active || hu->kind != SH_PIECE_CHESS) continue;
                    for (int32_t k = 0; k < hu->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
                        uint32_t synth_uid = SH_EQUIP_UID_BASE + hu->uid * 10u + (uint32_t)(k + 1);
                        uint32_t legacy_uid = hu->uid * 10u + (uint32_t)(k + 1);
                        if (synth_uid == cmd->uid || legacy_uid == cmd->uid) {
                            int16_t iid = hu->items[k];
                            for (int32_t m = k; m + 1 < hu->item_count && m + 1 < SH_MATCH_MAX_EQUIP; m++) {
                                hu->items[m] = hu->items[m + 1];
                            }
                            hu->item_count--;
                            hu->items[hu->item_count] = -1;
                            ShSharedItemPool *ipool = sh_match_item_pool_for(&lm->match, seat);
                            if (iid >= 0 && ipool && iid < ipool->num_items) {
                                sh_item_pool_on_remove(ipool, iid);
                            }
                            sync_seat_bonds(lm, seat);
                            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
                            mark_dirty_seat(lm, seat, true);
                            return SH_LIVE_OK;
                        }
                    }
                }
            }
            return SH_LIVE_ERR_BAD_TARGET;
        }

        case SH_CMD_ART: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t item_area = -1;
            ShMatchUnit *item = find_seat_unit(p, cmd->uid, &item_area);
            if (!item || item->kind != SH_PIECE_ITEM || item_area == 0) {
                return SH_LIVE_ERR_BAD_TARGET;
            }
            if (cmd->r < 0 || cmd->r >= SH_ROWS || cmd->c < 0 || cmd->c >= SH_COLS) {
                return SH_LIVE_ERR_ILLEGAL_TILE;
            }
            uint32_t target_uid = cmd->target_uid;
            if (target_uid == 0u) {
                for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
                    if (p->board[i].active && p->board[i].r == cmd->r && p->board[i].c == cmd->c) {
                        target_uid = p->board[i].uid;
                        break;
                    }
                }
            }
            char itmp[32];
            const char *iid_s = resolve_item_id_str(lm, item->chess_idx, itmp);
            if (lm->rules_rt && iid_s && iid_s[0]) {
                ShRuleEvent ev;
                memset(&ev, 0, sizeof(ev));
                ev.round = lm->round;
                ev.piece_uid = cmd->uid;
                ev.def_idx = item->chess_idx;
                ev.kind = SH_PIECE_ITEM;
                ShMatchErr merr = sh_item_meta_on_art(lm->rules_rt, seat, iid_s, cmd->uid, target_uid, &ev);
                if (merr != SH_MATCH_OK && merr != SH_MATCH_ERR_BAD_TARGET) {
                    return map_match_err(merr);
                }
            }
            int16_t consumed_idx = item->chess_idx;
            clear_match_unit_slot(item);
            if (consumed_idx >= 0 && consumed_idx < lm->match.item_pool.num_items) {
                sh_item_pool_on_remove(&lm->match.item_pool, consumed_idx);
            }
            lm->seats[seat].items_equipped++;
            sync_seat_bonds(lm, seat);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_REWARD: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            if (!lm->rules_rt || lm->rules_rt->seats[seat].offer_count <= 0) {
                return SH_LIVE_ERR_BAD_TARGET;
            }
            ShRuleOffer *off = &lm->rules_rt->seats[seat].offers[0];
            if (cmd->slot < 0 || cmd->slot >= off->count) return SH_LIVE_ERR_BAD_SLOT;
            const char *pick_id = off->ids[cmd->slot];
            int32_t hfree = find_free_hand_slot(p);
            if (hfree < 0) return SH_LIVE_ERR_HAND_FULL;
            int16_t def_idx = -1;
            if (off->kind == 2) {
                for (int32_t ii = 0; ii < lm->match.item_pool.num_items; ii++) {
                    char itmp[32];
                    if (strcmp(resolve_item_id_str(lm, ii, itmp), pick_id) == 0) {
                        def_idx = (int16_t)ii;
                        break;
                    }
                }
                if (def_idx < 0) def_idx = 0;
                ShMatchUnit *dst = &p->hand[hfree];
                clear_match_unit_slot(dst);
                dst->active = 1;
                dst->kind = SH_PIECE_ITEM;
                dst->uid = ++lm->match.next_uid;
                dst->chess_idx = def_idx;
                dst->star = 1;
            } else {
                int32_t nc = lm->match.catalog ? lm->match.catalog->num_chess : 0;
                for (int32_t ci = 0; ci < nc; ci++) {
                    char ctmp[32];
                    if (strcmp(resolve_chess_id_str(lm, ci, ctmp), pick_id) == 0) {
                        def_idx = (int16_t)ci;
                        break;
                    }
                }
                if (def_idx < 0) def_idx = 0;
                ShMatchUnit *dst = &p->hand[hfree];
                clear_match_unit_slot(dst);
                dst->active = 1;
                dst->kind = SH_PIECE_CHESS;
                dst->uid = ++lm->match.next_uid;
                dst->chess_idx = def_idx;
                dst->star = 1;
                dst->pool_copies = (uint8_t)sh_shared_pool_take(sh_match_pool_for(&lm->match, seat), def_idx, 1, false);
                /* Check 3-of-a-kind merge after granting chess from rewardOffer */
                ShMatchUnit *mcands[4];
                int32_t mcnt = 0;
                for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS && mcnt < 3; bi++) {
                    if (p->board[bi].active && p->board[bi].kind == SH_PIECE_CHESS &&
                        p->board[bi].chess_idx == def_idx && p->board[bi].star == 1) {
                        mcands[mcnt++] = &p->board[bi];
                    }
                }
                for (int32_t hi = 0; hi < SH_MATCH_HAND_SLOTS && mcnt < 3; hi++) {
                    if (p->hand[hi].active && p->hand[hi].kind == SH_PIECE_CHESS &&
                        p->hand[hi].chess_idx == def_idx && p->hand[hi].star == 1) {
                        mcands[mcnt++] = &p->hand[hi];
                    }
                }
                if (mcnt >= 3) {
                    uint8_t total_cp = (uint8_t)(mcands[0]->pool_copies + mcands[1]->pool_copies + mcands[2]->pool_copies);
                    mcands[0]->star = 2;
                    mcands[0]->pool_copies = total_cp;
                    clear_match_unit_slot(mcands[1]);
                    clear_match_unit_slot(mcands[2]);
                    ls->merges++;
                    ShRuleEvent mev;
                    memset(&mev, 0, sizeof(mev));
                    mev.round = lm->round;
                    mev.kind = SH_PIECE_CHESS;
                    mev.def_idx = def_idx;
                    mev.piece_uid = mcands[0]->uid;
                    sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_MERGE, &mev);
                    if (!p->is_bot) {
                        queue_human_merge_reward_offer(lm, seat);
                    }
                }
            }
            off->picks_left--;
            if (off->picks_left <= 0) {
                for (int32_t i = 0; i + 1 < lm->rules_rt->seats[seat].offer_count; i++) {
                    lm->rules_rt->seats[seat].offers[i] = lm->rules_rt->seats[seat].offers[i + 1];
                }
                lm->rules_rt->seats[seat].offer_count--;
            }
            sync_seat_bonds(lm, seat);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_COMMAND_CHOICE: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            if (!lm->rules_rt) return SH_LIVE_ERR_BAD_TARGET;
            ShMatchErr merr = sh_band_pick_command_draft(
                lm->rules_rt, seat, cmd->str_id[0] ? cmd->str_id : NULL, cmd->slot);
            if (merr != SH_MATCH_OK) return map_match_err(merr);
            sync_seat_bonds(lm, seat);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_BOND_GROUP: {
            if (lm->phase != SH_PHASE_INFO_CHECK) return SH_LIVE_ERR_WRONG_PHASE;
            if (lm->reroll_vote_active || p->ready) return SH_LIVE_ERR_WRONG_PHASE;
            if (cmd->has_setup_revision && cmd->setup_revision != lm->setup_revision) {
                return SH_LIVE_ERR_BAD_TARGET;
            }
            if (cmd->slot < 0 || cmd->slot > 1) return SH_LIVE_ERR_BAD_SLOT;
            if (lm->has_bond_choice) {
                apply_regulation_bond_group(lm, cmd->slot);
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    lm_resolve_seat_diy(lm, s, true);
                }
            }
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_REROLL_VOTE: {
            if (lm->phase != SH_PHASE_INFO_CHECK) return SH_LIVE_ERR_WRONG_PHASE;
            if (lm->reroll_vote_active) {
                if (cmd->slot > 0 && (uint32_t)cmd->slot != lm->reroll_vote_id) {
                    return SH_LIVE_ERR_BAD_TARGET;
                }
                uint32_t sbit = (UINT32_C(1) << (uint32_t)seat);
                if ((lm->reroll_vote_voters_mask & sbit) == 0u) return SH_LIVE_ERR_INVALID_SEAT;
                if (cmd->value == 0 && seat == lm->reroll_vote_proposer) {
                    lm_cancel_reroll_vote(lm, "cancelled", seat, now_ms);
                } else {
                    if (cmd->value != 0) {
                        lm->reroll_vote_agreed_mask |= sbit;
                        lm->reroll_vote_rejected_mask &= ~sbit;
                    } else {
                        lm->reroll_vote_rejected_mask |= sbit;
                        lm->reroll_vote_agreed_mask &= ~sbit;
                    }
                    lm_settle_reroll_vote(lm, now_ms);
                }
            } else if (cmd->value != 0) {
                /* Legacy direct reroll request compatibility when no vote is open */
                ShLiveErr rerr = sh_live_match_request_setup_reroll(lm, seat, -1, now_ms);
                if (rerr != SH_LIVE_OK) return rerr;
            }
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            return SH_LIVE_OK;
        }

        case SH_CMD_DIY_CHOOSE: {
            if (lm->phase != SH_PHASE_INFO_CHECK) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t tier = cmd->diy_tier;
            if (tier != 5 && tier != 6) return SH_LIVE_ERR_BAD_TARGET;
            ShDiyLoadout preset;
            lm_parse_seat_diy_preset(lm, seat, &preset);
            char cands[8][SH_LIVE_ID_MAX];
            int32_t nc = 0;
            for (int32_t i = 0; i < preset.pick_count && nc < 8; i++) {
                if (lm_diy_tier_of_slot_key(lm, preset.picks[i].slot_key) == tier) {
                    copy_str_bounded(cands[nc++], SH_LIVE_ID_MAX, preset.picks[i].char_id);
                }
            }
            int32_t nslots = 0;
            if (lm->rules_catalog) {
                for (int32_t si = 0; si < lm->rules_catalog->diy.slot_count; si++) {
                    if (lm->rules_catalog->diy.slots[si].tier == tier) nslots++;
                }
            }
            if (nslots <= 0) nslots = 2;
            if (nc <= nslots) return SH_LIVE_ERR_BAD_TARGET;
            int32_t want = nc < nslots ? nc : nslots;
            if (cmd->diy_char_count != want || cmd->diy_char_count > 4) return SH_LIVE_ERR_BAD_TARGET;
            /* Verify distinct and all in cands[] */
            for (int32_t i = 0; i < cmd->diy_char_count && i < 4; i++) {
                bool in_c = false;
                for (int32_t k = 0; k < nc && k < 8; k++) {
                    if (strcmp(cands[k], cmd->diy_char_ids[i]) == 0) { in_c = true; break; }
                }
                if (!in_c) return SH_LIVE_ERR_BAD_TARGET;
                for (int32_t j = 0; j < i; j++) {
                    if (strcmp(cmd->diy_char_ids[j], cmd->diy_char_ids[i]) == 0) return SH_LIVE_ERR_BAD_TARGET;
                }
            }
            if (tier == 5) {
                ls->diy_chosen_t5_cnt = cmd->diy_char_count;
                for (int32_t i = 0; i < cmd->diy_char_count; i++) {
                    copy_str_bounded(ls->diy_chosen_t5[i], SH_LIVE_ID_MAX, cmd->diy_char_ids[i]);
                }
                ls->diy_picked_t5 = true;
            } else {
                ls->diy_chosen_t6_cnt = cmd->diy_char_count;
                for (int32_t i = 0; i < cmd->diy_char_count; i++) {
                    copy_str_bounded(ls->diy_chosen_t6[i], SH_LIVE_ID_MAX, cmd->diy_char_ids[i]);
                }
                ls->diy_picked_t6 = true;
            }
            lm_resolve_seat_diy(lm, seat, false);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, false);
            return SH_LIVE_OK;
        }

        case SH_CMD_DIY_BRING: {
            if (lm->cfg.has_diy_bring && lm->phase != SH_PHASE_CUSTOM_CHECK) {
                return SH_LIVE_ERR_WRONG_PHASE;
            }
            if (ls->diy_bring_confirmed) return SH_LIVE_ERR_WRONG_PHASE;
            const char *sj = (cmd->diy_slots_json[0] == '[') ? cmd->diy_slots_json : "[]";
            /* Parse & validate slot IDs against active non-banned DIY slots and per-tier cap (<= 2) */
            char parsed_slots[12][SH_LIVE_ID_MAX];
            int32_t ps_cnt = 0;
            int32_t cnt_t5 = 0, cnt_t6 = 0;
            const char *sp = sj + 1;
            while (*sp && ps_cnt < 12) {
                while (*sp == ' ' || *sp == '\t' || *sp == ',') sp++;
                if (*sp == ']' || *sp == '\0') break;
                if (*sp != '"') { sp++; continue; }
                sp++;
                char sid[SH_LIVE_ID_MAX];
                size_t sn = 0u;
                while (*sp && *sp != '"') {
                    if (*sp == '\\' && sp[1]) sp++;
                    if (sn + 1u < sizeof(sid)) sid[sn++] = *sp;
                    sp++;
                }
                sid[sn] = '\0';
                if (*sp == '"') sp++;
                if (sn == 0u) continue;
                bool dup = false;
                for (int32_t j = 0; j < ps_cnt; j++) {
                    if (strcmp(parsed_slots[j], sid) == 0) { dup = true; break; }
                }
                if (dup) continue;
                /* Validate against active non-banned slots if seat has active DIY slots */
                if (ls->diy_active_count > 0) {
                    int32_t match_ai = -1;
                    for (int32_t ai = 0; ai < ls->diy_active_count; ai++) {
                        if (strcmp(ls->diy_active_slot[ai], sid) == 0) { match_ai = ai; break; }
                    }
                    if (match_ai < 0 || ls->diy_active_banned[match_ai]) return SH_LIVE_ERR_BAD_TARGET;
                    if (ls->diy_active_tier[match_ai] == 5 && ++cnt_t5 > 2) return SH_LIVE_ERR_BAD_TARGET;
                    if (ls->diy_active_tier[match_ai] == 6 && ++cnt_t6 > 2) return SH_LIVE_ERR_BAD_TARGET;
                }
                copy_str_bounded(parsed_slots[ps_cnt++], SH_LIVE_ID_MAX, sid);
            }
            ls->diy_bring_slot_count = ps_cnt;
            for (int32_t i = 0; i < ps_cnt; i++) {
                copy_str_bounded(ls->diy_bring_slots[i], SH_LIVE_ID_MAX, parsed_slots[i]);
            }
            ls->diy_bring_confirmed = true;
            copy_str_bounded(ls->diy_bring_json, sizeof(ls->diy_bring_json), sj);
            lm_resolve_seat_diy(lm, seat, false);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            if (lm->phase == SH_PHASE_CUSTOM_CHECK) {
                sh_live_match_run_bots(lm, now_ms);
                if (all_alive_seats_confirmed_diy(lm)) {
                    finish_custom_check_transition(lm, now_ms);
                }
            }
            return SH_LIVE_OK;
        }

        case SH_CMD_REVIVE: {
            if (!lm_revival_enabled(lm) || !lm->revival_window_open ||
                lm->phase != SH_PHASE_SETTLE || now_ms >= lm->revival_deadline_ms) {
                return SH_LIVE_ERR_WRONG_PHASE;
            }
            if (lm->match.players[seat].is_bot || ls->left) return SH_LIVE_ERR_INVALID_SEAT;
            if (p->eliminated) return SH_LIVE_ERR_ELIMINATED;
            if (cmd->r > 0 && cmd->r != lm->round) return SH_LIVE_ERR_WRONG_PHASE;
            if (cmd->str_id[0]) {
                char mid_s[32];
                format_match_id_str(mid_s, lm->match.match_id);
                if (strcmp(cmd->str_id, mid_s) != 0) return SH_LIVE_ERR_BAD_TARGET;
            }
            if (!lm_revival_donor_eligible(lm, seat)) return SH_LIVE_ERR_BAD_TARGET;
            int32_t target = -1;
            if (cmd->player_id_str[0]) {
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    if (strcmp(lm->player_ids[s], cmd->player_id_str) == 0) { target = s; break; }
                }
            } else if (cmd->slot >= 0 && cmd->slot < lm->match.num_players) {
                target = cmd->slot;
            }
            if (target < 0 || target == seat || !lm_revival_donor_for(lm, seat, target) ||
                !lm_revival_target_eligible(lm, target)) {
                return SH_LIVE_ERR_BAD_TARGET;
            }
            lm_perform_rescue(lm, seat, target);
            if (!lm_any_pending_death(lm)) {
                lm->revival_window_open = false;
                lm->phase_deadline_ms = now_ms;
            }
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            return SH_LIVE_OK;
        }

        case SH_CMD_KICK_VOTE: {
            if (lm->phase != SH_PHASE_SP_DRAFT && lm->phase != SH_PHASE_PREP) {
                return SH_LIVE_ERR_WRONG_PHASE;
            }
            if (p->is_bot || ls->left || !ls->connected) return SH_LIVE_ERR_INVALID_SEAT;
            if (lm->kick_vote_active) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t target = -1;
            if (cmd->player_id_str[0]) {
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    if (strcmp(lm->player_ids[s], cmd->player_id_str) == 0) { target = s; break; }
                }
            } else if (cmd->slot >= 0 && cmd->slot < lm->match.num_players) {
                target = cmd->slot;
            }
            if (target < 0 || target == seat || !lm_kick_target_eligible(lm, target)) {
                return SH_LIVE_ERR_BAD_TARGET;
            }
            if (lm->seat_kick_failed_round[target] == lm->round) return SH_LIVE_ERR_BAD_TARGET;
            if (lm->seat_kick_vote_at_ms[seat] > 0 && now_ms - lm->seat_kick_vote_at_ms[seat] < 300) {
                return SH_LIVE_ERR_WRONG_PHASE;
            }
            lm->seat_kick_vote_at_ms[seat] = now_ms;

            uint32_t vmask = 0u;
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if (s == target) continue;
                if (!lm->match.players[s].is_bot && !lm->seats[s].left && lm->seats[s].connected) {
                    vmask |= (UINT32_C(1) << (uint32_t)s);
                }
            }
            int32_t voters = __builtin_popcount(vmask);
            if (voters <= 0) return SH_LIVE_ERR_INVALID_SEAT;

            lm->kick_vote_active = true;
            lm->kick_vote_id = ++lm->kick_vote_seq;
            lm->kick_vote_proposer = seat;
            lm->kick_vote_target = target;
            lm->kick_vote_voters_mask = vmask;
            lm->kick_vote_agreed_mask = (UINT32_C(1) << (uint32_t)seat);
            lm->kick_vote_rejected_mask = 0u;
            lm->kick_vote_need = (voters / 2) + 1;
            lm->kick_vote_deadline_ms = now_ms + SH_KICK_VOTE_MS;
            lm_settle_kick_vote(lm, now_ms);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            return SH_LIVE_OK;
        }

        case SH_CMD_KICK_BALLOT: {
            if (!lm->kick_vote_active) return SH_LIVE_ERR_WRONG_PHASE;
            if (cmd->slot > 0 && (uint32_t)cmd->slot != lm->kick_vote_id) {
                return SH_LIVE_ERR_BAD_TARGET;
            }
            uint32_t sbit = (UINT32_C(1) << (uint32_t)seat);
            if (!ls->connected || ls->left || (lm->kick_vote_voters_mask & sbit) == 0u) {
                return SH_LIVE_ERR_INVALID_SEAT;
            }
            if (cmd->value == 0 && seat == lm->kick_vote_proposer) {
                lm_cancel_kick_vote(lm, "withdrawn");
            } else {
                if (cmd->value != 0) {
                    lm->kick_vote_agreed_mask |= sbit;
                    lm->kick_vote_rejected_mask &= ~sbit;
                } else {
                    lm->kick_vote_rejected_mask |= sbit;
                    lm->kick_vote_agreed_mask &= ~sbit;
                }
                lm_settle_kick_vote(lm, now_ms);
            }
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            return SH_LIVE_OK;
        }

        case SH_CMD_OFFER:
        case SH_CMD_OFFER_REFRESH: {
            /* No plugin offer window is open */
            return SH_LIVE_ERR_WRONG_PHASE;
        }

        case SH_CMD_UNIT_STATS: {
            if (lm->phase != SH_PHASE_ROUND_START && lm->phase != SH_PHASE_SP_DRAFT &&
                lm->phase != SH_PHASE_PREP) {
                return SH_LIVE_ERR_WRONG_PHASE;
            }
            lm->seat_unit_stats_seq[seat] = cmd->value >= 0 ? cmd->value : 0;
            lm->seat_unit_stats_pending_mask |= (UINT32_C(1) << (uint32_t)seat);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            return SH_LIVE_OK;
        }

        case SH_CMD_READY: {
            if (lm->phase != SH_PHASE_INFO_CHECK && lm->phase != SH_PHASE_BAND_DRAFT &&
                lm->phase != SH_PHASE_SP_DRAFT && lm->phase != SH_PHASE_PREP) {
                return SH_LIVE_ERR_WRONG_PHASE;
            }
            if (lm->phase == SH_PHASE_INFO_CHECK) {
                if (lm->reroll_vote_active) return SH_LIVE_ERR_WRONG_PHASE;
                if (cmd->has_setup_revision && cmd->setup_revision != lm->setup_revision) {
                    return SH_LIVE_ERR_BAD_TARGET;
                }
            }
            if (lm->phase == SH_PHASE_PREP && cmd->value != 0) {
                if (lm->rules_rt && lm->rules_rt->seats[seat].personal_choice.active) {
                    return SH_LIVE_ERR_WRONG_PHASE;
                }
                ls->afk_acted_this_prep = true;
            }
            p->ready = (cmd->value == 0) ? 0 : 1;
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);

            if (lm->phase == SH_PHASE_INFO_CHECK && all_alive_humans_ready(lm)) {
                enter_phase(lm, SH_PHASE_BAND_DRAFT, now_ms);
            } else if (lm->phase == SH_PHASE_PREP && all_alive_humans_ready(lm)) {
                sh_live_match_run_bots(lm, now_ms);
                start_combat_phase(lm, now_ms);
            }
            return SH_LIVE_OK;
        }

        case SH_CMD_NONE:
        default:
            return SH_LIVE_ERR_BAD_CMD;
    }
}

/* =========================================================================
 * Single-Pass Zero-Alloc Raw JSON g.* Parser
 * ========================================================================= */

typedef struct ShJsonScan {
    const char *p;
    const char *end;
} ShJsonScan;

static inline void jscan_ws(ShJsonScan *s) {
    while (s->p < s->end &&
           (*s->p == ' ' || *s->p == '\t' || *s->p == '\r' || *s->p == '\n')) {
        s->p++;
    }
}

static bool jscan_string(ShJsonScan *s, const char **out_ptr, size_t *out_len) {
    if (s->p >= s->end || *s->p != '"') return false;
    s->p++;
    const char *start = s->p;
    while (s->p < s->end && *s->p != '"') {
        unsigned char ch = (unsigned char)*s->p;
        if (ch < 0x20u) return false;
        if (ch == '\\') {
            s->p++;
            if (s->p >= s->end) return false;
            if (*s->p == 'u') {
                s->p++;
                if (s->p + 4 > s->end) return false;
                s->p += 4;
            } else {
                s->p++;
            }
        } else {
            s->p++;
        }
    }
    if (s->p >= s->end || *s->p != '"') return false;
    if (out_ptr) *out_ptr = start;
    if (out_len) *out_len = (size_t)(s->p - start);
    s->p++;
    return true;
}

static bool jscan_skip_val(ShJsonScan *s, int depth) {
    if (depth > 16) return false;
    jscan_ws(s);
    if (s->p >= s->end) return false;
    char ch = *s->p;
    if (ch == '"') return jscan_string(s, NULL, NULL);
    if (ch == '{') {
        s->p++;
        jscan_ws(s);
        if (s->p < s->end && *s->p == '}') { s->p++; return true; }
        for (;;) {
            if (!jscan_string(s, NULL, NULL)) return false;
            jscan_ws(s);
            if (s->p >= s->end || *s->p != ':') return false;
            s->p++;
            if (!jscan_skip_val(s, depth + 1)) return false;
            jscan_ws(s);
            if (s->p < s->end && *s->p == ',') { s->p++; jscan_ws(s); continue; }
            if (s->p < s->end && *s->p == '}') { s->p++; return true; }
            return false;
        }
    }
    if (ch == '[') {
        s->p++;
        jscan_ws(s);
        if (s->p < s->end && *s->p == ']') { s->p++; return true; }
        for (;;) {
            if (!jscan_skip_val(s, depth + 1)) return false;
            jscan_ws(s);
            if (s->p < s->end && *s->p == ',') { s->p++; jscan_ws(s); continue; }
            if (s->p < s->end && *s->p == ']') { s->p++; return true; }
            return false;
        }
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
        if (*s->p == '-') s->p++;
        if (s->p >= s->end || !(*s->p >= '0' && *s->p <= '9')) return false;
        while (s->p < s->end && *s->p >= '0' && *s->p <= '9') s->p++;
        if (s->p < s->end && *s->p == '.') {
            s->p++;
            if (s->p >= s->end || !(*s->p >= '0' && *s->p <= '9')) return false;
            while (s->p < s->end && *s->p >= '0' && *s->p <= '9') s->p++;
        }
        if (s->p < s->end && (*s->p == 'e' || *s->p == 'E')) {
            s->p++;
            if (s->p < s->end && (*s->p == '+' || *s->p == '-')) s->p++;
            if (s->p >= s->end || !(*s->p >= '0' && *s->p <= '9')) return false;
            while (s->p < s->end && *s->p >= '0' && *s->p <= '9') s->p++;
        }
        return true;
    }
    if ((size_t)(s->end - s->p) >= 4u && memcmp(s->p, "true", 4u) == 0) { s->p += 4; return true; }
    if ((size_t)(s->end - s->p) >= 5u && memcmp(s->p, "false", 5u) == 0) { s->p += 5; return true; }
    if ((size_t)(s->end - s->p) >= 4u && memcmp(s->p, "null", 4u) == 0) { s->p += 4; return true; }
    return false;
}

static bool jscan_int64(ShJsonScan *s, int64_t *out) {
    jscan_ws(s);
    if (s->p >= s->end) return false;
    bool neg = false;
    if (*s->p == '-') { neg = true; s->p++; }
    if (s->p >= s->end || !(*s->p >= '0' && *s->p <= '9')) return false;
    uint64_t acc = 0u;
    while (s->p < s->end && *s->p >= '0' && *s->p <= '9') {
        if (acc < (UINT64_MAX / 10u)) {
            acc = acc * 10u + (uint64_t)(*s->p - '0');
        }
        s->p++;
    }
    /* Skip optional fractional part */
    if (s->p < s->end && *s->p == '.') {
        s->p++;
        if (s->p >= s->end || !(*s->p >= '0' && *s->p <= '9')) return false;
        while (s->p < s->end && *s->p >= '0' && *s->p <= '9') s->p++;
    }
    *out = neg ? -(int64_t)acc : (int64_t)acc;
    return true;
}

static inline bool slice_eq(const char *p, size_t n, const char *lit) {
    size_t ln = strlen(lit);
    return n == ln && memcmp(p, lit, ln) == 0;
}

static ShMatchCmdType parse_cmd_type(const char *p, size_t n) {
    if (slice_eq(p, n, "g.pickBand") || slice_eq(p, n, "g.pick_band") ||
        slice_eq(p, n, "g.band")) return SH_CMD_PICK_BAND;
    if (slice_eq(p, n, "g.pickSp") || slice_eq(p, n, "g.pickSP") || slice_eq(p, n, "g.pick_sp")) return SH_CMD_PICK_SP;
    if (slice_eq(p, n, "g.pickChoice") || slice_eq(p, n, "g.pick_choice") || slice_eq(p, n, "g.choice")) return SH_CMD_PICK_CHOICE;
    if (slice_eq(p, n, "g.shopRefresh") || slice_eq(p, n, "g.shop.refresh") || slice_eq(p, n, "g.refresh")) return SH_CMD_SHOP_REFRESH;
    if (slice_eq(p, n, "g.shopBuy") || slice_eq(p, n, "g.shop.buy") || slice_eq(p, n, "g.buy")) return SH_CMD_SHOP_BUY;
    if (slice_eq(p, n, "g.shopLock") || slice_eq(p, n, "g.shop.lock") ||
        slice_eq(p, n, "g.shopFreeze") || slice_eq(p, n, "g.freeze")) return SH_CMD_SHOP_LOCK;
    if (slice_eq(p, n, "g.sell")) return SH_CMD_SELL;
    if (slice_eq(p, n, "g.buyXp") || slice_eq(p, n, "g.buyXP") ||
        slice_eq(p, n, "g.upgrade") || slice_eq(p, n, "g.shopUpgrade") ||
        slice_eq(p, n, "g.levelUp")) return SH_CMD_BUY_XP;
    if (slice_eq(p, n, "g.placeUnit") || slice_eq(p, n, "g.place") || slice_eq(p, n, "g.deploy")) return SH_CMD_PLACE_UNIT;
    if (slice_eq(p, n, "g.moveUnit") || slice_eq(p, n, "g.move")) return SH_CMD_MOVE_UNIT;
    if (slice_eq(p, n, "g.recallUnit") || slice_eq(p, n, "g.recall") || slice_eq(p, n, "g.withdraw")) return SH_CMD_RECALL_UNIT;
    if (slice_eq(p, n, "g.equipItem") || slice_eq(p, n, "g.equip")) return SH_CMD_EQUIP_ITEM;
    if (slice_eq(p, n, "g.unequip")) return SH_CMD_UNEQUIP;
    if (slice_eq(p, n, "g.reward")) return SH_CMD_REWARD;
    if (slice_eq(p, n, "g.destroy")) return SH_CMD_DESTROY;
    if (slice_eq(p, n, "g.art")) return SH_CMD_ART;
    if (slice_eq(p, n, "g.pause")) return SH_CMD_PAUSE;
    if (slice_eq(p, n, "g.peek")) return SH_CMD_PEEK;
    if (slice_eq(p, n, "g.autoplay")) return SH_CMD_AUTOPLAY;
    if (slice_eq(p, n, "g.revive")) return SH_CMD_REVIVE;
    if (slice_eq(p, n, "g.kickVote")) return SH_CMD_KICK_VOTE;
    if (slice_eq(p, n, "g.kickBallot")) return SH_CMD_KICK_BALLOT;
    if (slice_eq(p, n, "g.bondGroup")) return SH_CMD_BOND_GROUP;
    if (slice_eq(p, n, "g.rerollVote")) return SH_CMD_REROLL_VOTE;
    if (slice_eq(p, n, "g.diyChoose")) return SH_CMD_DIY_CHOOSE;
    if (slice_eq(p, n, "g.diyBring")) return SH_CMD_DIY_BRING;
    if (slice_eq(p, n, "g.command") || slice_eq(p, n, "g.bandCmd") ||
        slice_eq(p, n, "g.band_cmd") || slice_eq(p, n, "g.bandCommand") ||
        slice_eq(p, n, "g.bandSkill") || slice_eq(p, n, "g.useBandCmd")) return SH_CMD_BAND_CMD;
    if (slice_eq(p, n, "g.commandChoice")) return SH_CMD_COMMAND_CHOICE;
    if (slice_eq(p, n, "g.offer")) return SH_CMD_OFFER;
    if (slice_eq(p, n, "g.offerRefresh")) return SH_CMD_OFFER_REFRESH;
    if (slice_eq(p, n, "g.unitStats")) return SH_CMD_UNIT_STATS;
    if (slice_eq(p, n, "g.sim")) return SH_CMD_SIM;
    if (slice_eq(p, n, "g.bondPlan")) return SH_CMD_BOND_PLAN;
    if (slice_eq(p, n, "g.emote")) return SH_CMD_EMOTE;
    if (slice_eq(p, n, "g.bandHold")) return SH_CMD_BAND_HOLD;
    if (slice_eq(p, n, "g.bandCancel")) return SH_CMD_BAND_CANCEL;
    if (slice_eq(p, n, "g.bandLock")) return SH_CMD_BAND_LOCK;
    if (slice_eq(p, n, "g.bandSkip")) return SH_CMD_BAND_SKIP;
    if (slice_eq(p, n, "g.bandFocus")) return SH_CMD_BAND_FOCUS;
    if (slice_eq(p, n, "g.ready") || slice_eq(p, n, "g.infoReady")) return SH_CMD_READY;
    if (slice_eq(p, n, "g.speedVote")) return SH_CMD_SPEED_VOTE;
    if (slice_eq(p, n, "g.setSpeed") || slice_eq(p, n, "g.speed")) return SH_CMD_SET_SPEED;
    if (slice_eq(p, n, "g.watch")) return SH_CMD_WATCH;
    if (slice_eq(p, n, "g.leave")) return SH_CMD_LEAVE;
    return SH_CMD_NONE;
}

static bool parse_trailing_int_slice(const char *p, size_t n, int32_t *out) {
    if (!p || n == 0u || !out) return false;
    size_t i = n;
    while (i > 0u && p[i - 1u] >= '0' && p[i - 1u] <= '9') i--;
    if (i == n) return false;
    uint64_t acc = 0u;
    for (; i < n; i++) {
        if (acc < (UINT64_MAX / 10u)) acc = acc * 10u + (uint64_t)(p[i] - '0');
    }
    *out = (int32_t)acc;
    return true;
}

static uint8_t parse_dir_str(const char *p, size_t n) {
    if (slice_eq(p, n, "UP") || slice_eq(p, n, "U") || slice_eq(p, n, "up")) return SH_DIR_UP;
    if (slice_eq(p, n, "RIGHT") || slice_eq(p, n, "R") || slice_eq(p, n, "right")) return SH_DIR_RIGHT;
    if (slice_eq(p, n, "DOWN") || slice_eq(p, n, "D") || slice_eq(p, n, "down")) return SH_DIR_DOWN;
    if (slice_eq(p, n, "LEFT") || slice_eq(p, n, "L") || slice_eq(p, n, "left")) return SH_DIR_LEFT;
    return SH_DIR_RIGHT;
}

ShLiveErr sh_live_match_parse_cmd_json(const char *json, size_t len, int32_t seat,
                                       ShMatchCmd *out_cmd) {
    if (!json || len == 0u || !out_cmd) return SH_LIVE_ERR_INVALID_ARG;
    memset(out_cmd, 0, sizeof(*out_cmd));
    out_cmd->seat = seat;
    out_cmd->slot = -1;
    out_cmd->r = -1;
    out_cmd->c = -1;
    out_cmd->dir = SH_DIR_RIGHT;
    out_cmd->value = -1;
    out_cmd->rid = 0u;
    out_cmd->replace_uid = 0u;
    out_cmd->to_area = 0;
    out_cmd->to_idx = -1;

    ShJsonScan sc = { json, json + len };
    jscan_ws(&sc);
    if (sc.p >= sc.end || *sc.p != '{') return SH_LIVE_ERR_BAD_JSON;
    sc.p++;
    jscan_ws(&sc);
    if (sc.p >= sc.end) return SH_LIVE_ERR_BAD_JSON;
    if (*sc.p == '}') return SH_LIVE_ERR_BAD_CMD;

    bool has_value_field = false;

    for (;;) {
        const char *kptr = NULL;
        size_t klen = 0u;
        if (!jscan_string(&sc, &kptr, &klen)) return SH_LIVE_ERR_BAD_JSON;
        jscan_ws(&sc);
        if (sc.p >= sc.end || *sc.p != ':') return SH_LIVE_ERR_BAD_JSON;
        sc.p++;
        jscan_ws(&sc);
        if (sc.p >= sc.end) return SH_LIVE_ERR_BAD_JSON;

        if (slice_eq(kptr, klen, "t") || slice_eq(kptr, klen, "type")) {
            const char *vptr = NULL;
            size_t vlen = 0u;
            if (!jscan_string(&sc, &vptr, &vlen)) return SH_LIVE_ERR_BAD_JSON;
            out_cmd->type = parse_cmd_type(vptr, vlen);
        } else if (slice_eq(kptr, klen, "rid")) {
            if (*sc.p == '"') {
                const char *vptr = NULL;
                size_t vlen = 0u;
                if (!jscan_string(&sc, &vptr, &vlen)) return SH_LIVE_ERR_BAD_JSON;
                int32_t iv = 0;
                if (parse_trailing_int_slice(vptr, vlen, &iv) && iv > 0) out_cmd->rid = (uint32_t)iv;
            } else {
                int64_t v = 0;
                if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                if (v > 0) out_cmd->rid = (uint32_t)v;
            }
        } else if (slice_eq(kptr, klen, "effectId") || slice_eq(kptr, klen, "effect") ||
                   slice_eq(kptr, klen, "skillId") || slice_eq(kptr, klen, "commandId") ||
                   slice_eq(kptr, klen, "bondId") || slice_eq(kptr, klen, "offerId") ||
                   (slice_eq(kptr, klen, "id") && *sc.p == '"')) {
            if ((size_t)(sc.end - sc.p) >= 4u && memcmp(sc.p, "null", 4u) == 0) {
                sc.p += 4;
                out_cmd->str_id[0] = '\0';
            } else {
                const char *vptr = NULL;
                size_t vlen = 0u;
                if (!jscan_string(&sc, &vptr, &vlen)) return SH_LIVE_ERR_BAD_JSON;
                size_t cp = vlen < (sizeof(out_cmd->str_id) - 1u) ? vlen : (sizeof(out_cmd->str_id) - 1u);
                memcpy(out_cmd->str_id, vptr, cp);
                out_cmd->str_id[cp] = '\0';
            }
        } else if (slice_eq(kptr, klen, "subIds") && *sc.p == '[') {
            out_cmd->has_sub_ids = true;
            out_cmd->sub_id_count = 0;
            sc.p++;
            jscan_ws(&sc);
            if (sc.p < sc.end && *sc.p == ']') {
                sc.p++;
            } else {
                for (;;) {
                    jscan_ws(&sc);
                    if (sc.p >= sc.end) return SH_LIVE_ERR_BAD_JSON;
                    if (*sc.p == '"') {
                        const char *vp = NULL; size_t vl = 0u;
                        if (!jscan_string(&sc, &vp, &vl)) return SH_LIVE_ERR_BAD_JSON;
                        if (vl > 0u && out_cmd->sub_id_count < 4) {
                            size_t cp = vl < (SH_LIVE_ID_MAX - 1u) ? vl : (SH_LIVE_ID_MAX - 1u);
                            memcpy(out_cmd->sub_ids[out_cmd->sub_id_count], vp, cp);
                            out_cmd->sub_ids[out_cmd->sub_id_count][cp] = '\0';
                            out_cmd->sub_id_count++;
                        }
                    } else {
                        if (!jscan_skip_val(&sc, 1)) return SH_LIVE_ERR_BAD_JSON;
                    }
                    jscan_ws(&sc);
                    if (sc.p >= sc.end) return SH_LIVE_ERR_BAD_JSON;
                    if (*sc.p == ',') { sc.p++; continue; }
                    if (*sc.p == ']') { sc.p++; break; }
                    return SH_LIVE_ERR_BAD_JSON;
                }
            }
        } else if (slice_eq(kptr, klen, "playerId") || slice_eq(kptr, klen, "targetId")) {
            if ((size_t)(sc.end - sc.p) >= 4u && memcmp(sc.p, "null", 4u) == 0) {
                sc.p += 4;
            } else if (*sc.p == '"') {
                const char *vp = NULL; size_t vl = 0u;
                if (!jscan_string(&sc, &vp, &vl)) return SH_LIVE_ERR_BAD_JSON;
                size_t cp = vl < (SH_LIVE_ID_MAX - 1u) ? vl : (SH_LIVE_ID_MAX - 1u);
                memcpy(out_cmd->player_id_str, vp, cp);
                out_cmd->player_id_str[cp] = '\0';
            } else {
                if (!jscan_skip_val(&sc, 1)) return SH_LIVE_ERR_BAD_JSON;
            }
        } else if (slice_eq(kptr, klen, "matchId") && *sc.p == '"') {
            const char *vp = NULL; size_t vl = 0u;
            if (!jscan_string(&sc, &vp, &vl)) return SH_LIVE_ERR_BAD_JSON;
            if (out_cmd->str_id[0] == '\0') {
                size_t cp = vl < (sizeof(out_cmd->str_id) - 1u) ? vl : (sizeof(out_cmd->str_id) - 1u);
                memcpy(out_cmd->str_id, vp, cp);
                out_cmd->str_id[cp] = '\0';
            }
        } else if (slice_eq(kptr, klen, "round")) {
            int64_t v = 0;
            if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
            if (out_cmd->r < 0) out_cmd->r = (int32_t)v;
        } else if (slice_eq(kptr, klen, "tier")) {
            int64_t v = 0;
            if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
            out_cmd->diy_tier = (int32_t)v;
        } else if (slice_eq(kptr, klen, "setupRevision") || slice_eq(kptr, klen, "revision")) {
            int64_t v = 0;
            if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
            out_cmd->setup_revision = (int32_t)v;
            out_cmd->has_setup_revision = true;
        } else if (slice_eq(kptr, klen, "charIds") && *sc.p == '[') {
            out_cmd->diy_char_count = 0;
            sc.p++;
            jscan_ws(&sc);
            if (sc.p < sc.end && *sc.p == ']') {
                sc.p++;
            } else {
                for (;;) {
                    jscan_ws(&sc);
                    if (sc.p >= sc.end) return SH_LIVE_ERR_BAD_JSON;
                    if (*sc.p == '"') {
                        const char *vp = NULL; size_t vl = 0u;
                        if (!jscan_string(&sc, &vp, &vl)) return SH_LIVE_ERR_BAD_JSON;
                        if (vl > 0u && out_cmd->diy_char_count < 4) {
                            size_t cp = vl < (SH_LIVE_ID_MAX - 1u) ? vl : (SH_LIVE_ID_MAX - 1u);
                            memcpy(out_cmd->diy_char_ids[out_cmd->diy_char_count], vp, cp);
                            out_cmd->diy_char_ids[out_cmd->diy_char_count][cp] = '\0';
                            out_cmd->diy_char_count++;
                        }
                    } else {
                        if (!jscan_skip_val(&sc, 1)) return SH_LIVE_ERR_BAD_JSON;
                    }
                    jscan_ws(&sc);
                    if (sc.p < sc.end && *sc.p == ',') { sc.p++; continue; }
                    if (sc.p < sc.end && *sc.p == ']') { sc.p++; break; }
                    return SH_LIVE_ERR_BAD_JSON;
                }
            }
        } else if (slice_eq(kptr, klen, "slots") && *sc.p == '[') {
            const char *astart = sc.p;
            if (!jscan_skip_val(&sc, 1)) return SH_LIVE_ERR_BAD_JSON;
            size_t alen = (size_t)(sc.p - astart);
            if (alen >= 2u && alen < sizeof(out_cmd->diy_slots_json)) {
                memcpy(out_cmd->diy_slots_json, astart, alen);
                out_cmd->diy_slots_json[alen] = '\0';
            }
        } else if (slice_eq(kptr, klen, "slot") || slice_eq(kptr, klen, "idx") ||
                   slice_eq(kptr, klen, "index") || slice_eq(kptr, klen, "band") ||
                   slice_eq(kptr, klen, "bandId") || slice_eq(kptr, klen, "sp") ||
                   slice_eq(kptr, klen, "spId") || slice_eq(kptr, klen, "choice") ||
                   slice_eq(kptr, klen, "choiceId") || slice_eq(kptr, klen, "targetSeat") ||
                   slice_eq(kptr, klen, "fieldId") || slice_eq(kptr, klen, "voteId")) {
            if ((size_t)(sc.end - sc.p) >= 4u && memcmp(sc.p, "null", 4u) == 0) {
                sc.p += 4;
            } else if (*sc.p == '"') {
                const char *vptr = NULL;
                size_t vlen = 0u;
                if (!jscan_string(&sc, &vptr, &vlen)) return SH_LIVE_ERR_BAD_JSON;
                if (vlen > 0u && slice_eq(kptr, klen, "fieldId")) {
                    size_t cp = vlen < (sizeof(out_cmd->field_id_str) - 1u) ? vlen : (sizeof(out_cmd->field_id_str) - 1u);
                    memcpy(out_cmd->field_id_str, vptr, cp);
                    out_cmd->field_id_str[cp] = '\0';
                }
                if (vlen > 0u && (slice_eq(kptr, klen, "bandId") || slice_eq(kptr, klen, "band") ||
                                  slice_eq(kptr, klen, "spId") || slice_eq(kptr, klen, "choiceId"))) {
                    size_t cp = vlen < (sizeof(out_cmd->str_id) - 1u) ? vlen : (sizeof(out_cmd->str_id) - 1u);
                    memcpy(out_cmd->str_id, vptr, cp);
                    out_cmd->str_id[cp] = '\0';
                }
                int32_t parsed = -1;
                if (out_cmd->slot < 0 && parse_trailing_int_slice(vptr, vlen, &parsed)) {
                    out_cmd->slot = parsed;
                } else if (out_cmd->slot < 0 && vlen > 0u &&
                           (slice_eq(kptr, klen, "bandId") || slice_eq(kptr, klen, "band") ||
                            slice_eq(kptr, klen, "spId") || slice_eq(kptr, klen, "choiceId"))) {
                    out_cmd->slot = 0;
                }
            } else {
                int64_t v = 0;
                if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                out_cmd->slot = (int32_t)v;
            }
        } else if (slice_eq(kptr, klen, "uid") || slice_eq(kptr, klen, "unitId") ||
                   slice_eq(kptr, klen, "itemUid")) {
            int64_t v = 0;
            if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
            if (v >= 0) out_cmd->uid = (uint32_t)v;
        } else if (slice_eq(kptr, klen, "replaceUid")) {
            if ((size_t)(sc.end - sc.p) >= 4u && memcmp(sc.p, "null", 4u) == 0) {
                sc.p += 4;
                out_cmd->replace_uid = 0u;
            } else {
                int64_t v = 0;
                if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                if (v >= 0) out_cmd->replace_uid = (uint32_t)v;
            }
        } else if (slice_eq(kptr, klen, "target") && *sc.p == '{') {
            sc.p++;
            jscan_ws(&sc);
            if (sc.p < sc.end && *sc.p == '}') {
                sc.p++;
            } else {
                for (;;) {
                    const char *nk = NULL;
                    size_t nkl = 0u;
                    if (!jscan_string(&sc, &nk, &nkl)) return SH_LIVE_ERR_BAD_JSON;
                    jscan_ws(&sc);
                    if (sc.p >= sc.end || *sc.p != ':') return SH_LIVE_ERR_BAD_JSON;
                    sc.p++;
                    jscan_ws(&sc);
                    if (sc.p >= sc.end) return SH_LIVE_ERR_BAD_JSON;
                    if (slice_eq(nk, nkl, "uid") || slice_eq(nk, nkl, "unitId")) {
                        int64_t v = 0;
                        if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                        if (v >= 0) {
                            out_cmd->uid = (uint32_t)v;
                            out_cmd->target_uid = (uint32_t)v;
                        }
                    } else if (slice_eq(nk, nkl, "slot") || slice_eq(nk, nkl, "idx")) {
                        int64_t v = 0;
                        if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                        out_cmd->slot = (int32_t)v;
                    } else if (slice_eq(nk, nkl, "r") || slice_eq(nk, nkl, "row")) {
                        int64_t v = 0;
                        if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                        out_cmd->r = (int32_t)v;
                    } else if (slice_eq(nk, nkl, "c") || slice_eq(nk, nkl, "col")) {
                        int64_t v = 0;
                        if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                        out_cmd->c = (int32_t)v;
                    } else {
                        if (!jscan_skip_val(&sc, 1)) return SH_LIVE_ERR_BAD_JSON;
                    }
                    jscan_ws(&sc);
                    if (sc.p < sc.end && *sc.p == ',') { sc.p++; jscan_ws(&sc); continue; }
                    if (sc.p < sc.end && *sc.p == '}') { sc.p++; break; }
                    return SH_LIVE_ERR_BAD_JSON;
                }
            }
        } else if (slice_eq(kptr, klen, "targetUid") || slice_eq(kptr, klen, "target") ||
                   slice_eq(kptr, klen, "toUid")) {
            if ((size_t)(sc.end - sc.p) >= 4u && memcmp(sc.p, "null", 4u) == 0) {
                sc.p += 4;
            } else {
                int64_t v = 0;
                if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                if (v >= 0) out_cmd->target_uid = (uint32_t)v;
            }
        } else if (slice_eq(kptr, klen, "to") && *sc.p == '{') {
            sc.p++;
            jscan_ws(&sc);
            if (sc.p < sc.end && *sc.p == '}') {
                sc.p++;
            } else {
                for (;;) {
                    const char *nk = NULL;
                    size_t nkl = 0u;
                    if (!jscan_string(&sc, &nk, &nkl)) return SH_LIVE_ERR_BAD_JSON;
                    jscan_ws(&sc);
                    if (sc.p >= sc.end || *sc.p != ':') return SH_LIVE_ERR_BAD_JSON;
                    sc.p++;
                    jscan_ws(&sc);
                    if (sc.p >= sc.end) return SH_LIVE_ERR_BAD_JSON;
                    if (slice_eq(nk, nkl, "r") || slice_eq(nk, nkl, "row")) {
                        int64_t v = 0;
                        if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                        out_cmd->r = (int32_t)v;
                    } else if (slice_eq(nk, nkl, "c") || slice_eq(nk, nkl, "col")) {
                        int64_t v = 0;
                        if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                        out_cmd->c = (int32_t)v;
                    } else if (slice_eq(nk, nkl, "idx") || slice_eq(nk, nkl, "index") ||
                               slice_eq(nk, nkl, "slot")) {
                        int64_t v = 0;
                        if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                        out_cmd->to_idx = (int32_t)v;
                    } else if (slice_eq(nk, nkl, "area") || slice_eq(nk, nkl, "zone")) {
                        const char *av = NULL;
                        size_t avl = 0u;
                        if (!jscan_string(&sc, &av, &avl)) return SH_LIVE_ERR_BAD_JSON;
                        if (slice_eq(av, avl, "board")) {
                            out_cmd->to_area = 1;
                        } else if (slice_eq(av, avl, "hand")) {
                            out_cmd->to_area = 2;
                            out_cmd->r = -1;
                            out_cmd->c = -1;
                        } else if (slice_eq(av, avl, "temp")) {
                            out_cmd->to_area = 3;
                            out_cmd->r = -1;
                            out_cmd->c = -1;
                        }
                    } else if (slice_eq(nk, nkl, "dir")) {
                        if (*sc.p == '"') {
                            const char *dv = NULL;
                            size_t dvl = 0u;
                            if (!jscan_string(&sc, &dv, &dvl)) return SH_LIVE_ERR_BAD_JSON;
                            out_cmd->dir = parse_dir_str(dv, dvl);
                        } else {
                            int64_t v = 0;
                            if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                            out_cmd->dir = (v >= 0 && v <= 3) ? (uint8_t)v : SH_DIR_RIGHT;
                        }
                    } else {
                        if (!jscan_skip_val(&sc, 1)) return SH_LIVE_ERR_BAD_JSON;
                    }
                    jscan_ws(&sc);
                    if (sc.p < sc.end && *sc.p == ',') { sc.p++; jscan_ws(&sc); continue; }
                    if (sc.p < sc.end && *sc.p == '}') { sc.p++; break; }
                    return SH_LIVE_ERR_BAD_JSON;
                }
            }
        } else if (slice_eq(kptr, klen, "r") || slice_eq(kptr, klen, "row")) {
            int64_t v = 0;
            if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
            out_cmd->r = (int32_t)v;
        } else if (slice_eq(kptr, klen, "c") || slice_eq(kptr, klen, "col")) {
            int64_t v = 0;
            if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
            out_cmd->c = (int32_t)v;
        } else if (slice_eq(kptr, klen, "dir")) {
            if (*sc.p == '"') {
                const char *vptr = NULL;
                size_t vlen = 0u;
                if (!jscan_string(&sc, &vptr, &vlen)) return SH_LIVE_ERR_BAD_JSON;
                out_cmd->dir = parse_dir_str(vptr, vlen);
            } else {
                int64_t v = 0;
                if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                out_cmd->dir = (v >= 0 && v <= 3) ? (uint8_t)v : SH_DIR_RIGHT;
            }
        } else if (slice_eq(kptr, klen, "stream")) {
            if ((size_t)(sc.end - sc.p) >= 4u && memcmp(sc.p, "true", 4u) == 0) {
                sc.p += 4;
                has_value_field = true;
                out_cmd->value = 0; /* stream: true -> disable local replica */
            } else if ((size_t)(sc.end - sc.p) >= 5u && memcmp(sc.p, "false", 5u) == 0) {
                sc.p += 5;
            } else {
                if (!jscan_skip_val(&sc, 0)) return SH_LIVE_ERR_BAD_JSON;
            }
        } else if (slice_eq(kptr, klen, "speed") || slice_eq(kptr, klen, "locked") ||
                   slice_eq(kptr, klen, "lock") || slice_eq(kptr, klen, "freeze") ||
                   slice_eq(kptr, klen, "ready") || slice_eq(kptr, klen, "value") ||
                   slice_eq(kptr, klen, "agree") || slice_eq(kptr, klen, "on") ||
                   slice_eq(kptr, klen, "open") || slice_eq(kptr, klen, "local") ||
                   slice_eq(kptr, klen, "seq")) {
            has_value_field = true;
            if ((size_t)(sc.end - sc.p) >= 4u && memcmp(sc.p, "true", 4u) == 0) {
                sc.p += 4;
                out_cmd->value = 1;
            } else if ((size_t)(sc.end - sc.p) >= 5u && memcmp(sc.p, "false", 5u) == 0) {
                sc.p += 5;
                out_cmd->value = 0;
            } else if ((size_t)(sc.end - sc.p) >= 4u && memcmp(sc.p, "null", 4u) == 0) {
                sc.p += 4;
                out_cmd->value = 0;
            } else {
                int64_t v = 0;
                if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
                out_cmd->value = (int32_t)v;
            }
        } else {
            if (!jscan_skip_val(&sc, 0)) return SH_LIVE_ERR_BAD_JSON;
        }

        jscan_ws(&sc);
        if (sc.p < sc.end && *sc.p == ',') {
            sc.p++;
            jscan_ws(&sc);
            continue;
        }
        if (sc.p < sc.end && *sc.p == '}') {
            sc.p++;
            break;
        }
        return SH_LIVE_ERR_BAD_JSON;
    }

    jscan_ws(&sc);
    if (sc.p != sc.end) return SH_LIVE_ERR_BAD_JSON;
    if (out_cmd->type == SH_CMD_NONE) return SH_LIVE_ERR_BAD_CMD;

    /* Default ready value to 1 if omitted in {"t":"g.ready"} */
    if (out_cmd->type == SH_CMD_READY && !has_value_field) {
        out_cmd->value = 1;
    }
    return SH_LIVE_OK;
}

ShLiveErr sh_live_match_handle_json(ShLiveMatch *lm, int32_t seat,
                                    const char *json, size_t len, int64_t now_ms) {
    ShMatchCmd cmd;
    ShLiveErr perr = sh_live_match_parse_cmd_json(json, len, seat, &cmd);
    if (perr != SH_LIVE_OK) return perr;
    return sh_live_match_handle_cmd(lm, &cmd, now_ms);
}

/* =========================================================================
 * Native Pure-C23 AI Bot Prep Planner + sh_bot_refine_formation
 * ========================================================================= */

typedef struct ShBotCandCtx {
    const ShLiveMatch *lm;
    const ShGrid      *grid;
    int16_t            chess_idx[SH_BOT_MAX_UNITS];
} ShBotCandCtx;

static int32_t bot_cand_fn(void *ctx_ptr, int32_t unit_idx, const ShBotUnit *unit,
                           ShBotUnitCand *out_cands, int32_t max_cands) {
    (void)unit;
    const ShBotCandCtx *ctx = (const ShBotCandCtx *)ctx_ptr;
    if (!ctx || !ctx->lm || unit_idx < 0 || unit_idx >= SH_BOT_MAX_UNITS || max_cands <= 0) return 0;

    int32_t cid = ctx->chess_idx[unit_idx];
    const ShUnitDefEntry *gd_e = resolve_chess_def(ctx->lm, cid);
    bool ranged = chess_is_ranged(ctx->lm, cid);
    const int32_t *rel_rc = gd_e ? gd_e->rel_range_rc
                                 : (ranged ? SH_DEFAULT_RANGED_RANGE : SH_DEFAULT_MELEE_RANGE);
    int32_t rel_cnt = gd_e ? gd_e->rel_range_count : (ranged ? 8 : 2);

    static const ShDir dirs[4] = { SH_DIR_RIGHT, SH_DIR_UP, SH_DIR_DOWN, SH_DIR_LEFT };
    int32_t written = 0;

    for (int32_t r = SH_BOARD_R0; r <= SH_BOARD_R1 && written < max_cands; r++) {
        for (int32_t c = SH_BOARD_C0 + 1; c <= SH_BOARD_C1 - 1 && written < max_cands; c++) {
            if (ctx->grid && !sh_grid_can_stand(ctx->grid, r, c, ranged)) continue;
            int16_t key = (int16_t)sh_tile_key(r, c);
            for (int32_t di = 0; di < 4 && written < max_cands; di++) {
                ShBotUnitCand *cand = &out_cands[written];
                cand->key = key;
                cand->dir = (uint8_t)dirs[di];
                sh_bot_build_cover(rel_rc, rel_cnt, r, c, dirs[di], 0, cand->cover);
                written++;
            }
        }
    }
    return written;
}

static int32_t build_route_tiles_from_grid(const ShGrid *grid, int32_t sr, int32_t sc,
                                           int32_t er, int32_t ec, bool allow_diag,
                                           int16_t out_tiles[SH_TILES]) {
    if (grid) {
        int32_t wp_rc[SH_TILES * 2];
        int32_t npts = sh_grid_waypoints_ro(grid, sr, sc, er, ec, allow_diag, false,
                                            wp_rc, SH_TILES, NULL);
        if (npts > 0) {
            int32_t tcnt = 0;
            for (int32_t i = 0; i < npts && tcnt < SH_TILES; i++) {
                int16_t k = (int16_t)sh_tile_key(wp_rc[i * 2], wp_rc[i * 2 + 1]);
                if (tcnt == 0 || out_tiles[tcnt - 1] != k) {
                    out_tiles[tcnt++] = k;
                }
            }
            if (tcnt > 0) return tcnt;
        }
    }
    int32_t tcnt = 0;
    int32_t cr = sr, cc = sc;
    out_tiles[tcnt++] = (int16_t)sh_tile_key(cr, cc);
    while ((cr != er || cc != ec) && tcnt < SH_TILES) {
        if (cc > ec) cc--;
        else if (cc < ec) cc++;
        if (allow_diag) {
            if (cr > er) cr--;
            else if (cr < er) cr++;
        } else if (cc == ec) {
            if (cr > er) cr--;
            else if (cr < er) cr++;
        }
        out_tiles[tcnt++] = (int16_t)sh_tile_key(cr, cc);
    }
    return tcnt;
}

static bool is_boss_stationary(const ShLiveMatch *lm) {
    if (!lm) return false;
    const char *bid = lm->hidden_core_active ? lm->hidden_boss_id : lm->boss_id;
    if (!bid || bid[0] == '\0') return true;
    /* Official patrolling bosses (patrol (3,9)<->(2,3)<->(5,9)); all other bosses wait at (3,10) */
    if (strcmp(bid, "boss_2") == 0 || strcmp(bid, "boss_5") == 0 || strcmp(bid, "boss_9") == 0) {
        return false;
    }
    return true;
}

static void build_bot_route_model(ShLiveMatch *lm, const ShGrid *grid, ShBotModel *model) {
    memset(model, 0, sizeof(*model));
    bool is_boss = (lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active;
    const ShWaveTemplate *wt = NULL;
    if (is_boss && lm->boss_wave) wt = lm->boss_wave;
    else if (lm->cfg.round_waves && lm->round >= 1 && lm->round <= lm->cfg.round_wave_count)
        wt = lm->cfg.round_waves[lm->round - 1];
    else if (lm->shared_wave) wt = lm->shared_wave;

    if (wt && wt->count > 0 && grid) {
        /* Extract up to 4 distinct spawn->goal routes */
        int32_t seen_start[4] = { -1, -1, -1, -1 };
        int32_t seen_cnt = 0;
        for (int32_t i = 0; i < wt->count && model->route_count < 4; i++) {
            const ShSpawnEntry *se = &wt->entries[i];
            int32_t sr = (int32_t)floor(se->y + 0.5);
            int32_t sc = (int32_t)floor(se->x + 0.5);
            int32_t sk = sh_tile_key(sr, sc);
            bool dup = false;
            for (int32_t j = 0; j < seen_cnt; j++) {
                if (seen_start[j] == sk) { dup = true; break; }
            }
            if (dup) continue;
            if (seen_cnt < 4) seen_start[seen_cnt++] = sk;

            int32_t er = SH_BOARD_R0;
            int32_t ec = SH_BOARD_C0;
            if (se->route.leg_count > 0) {
                er = se->route.legs[se->route.leg_count - 1].r;
                ec = se->route.legs[se->route.leg_count - 1].c;
            }

            int16_t tiles[SH_TILES];
            int32_t tcnt = build_route_tiles_from_grid(grid, sr, sc, er, ec,
                                                       se->route.allow_diagonal, tiles);
            sh_bot_route_init(&model->routes[model->route_count++],
                              se->motion == SH_MOTION_FLY, 1.0, tiles, tcnt);
        }
    }

    if (model->route_count == 0) {
        if (lm->data_store != NULL && grid != NULL) {
            if (is_boss && is_boss_stationary(lm)) {
                /* Stationary col-10 boss sits at boss-field (3,10) == normal-board (10,10): focus ALL DPS there */
                int16_t btiles[3];
                btiles[0] = (int16_t)sh_tile_key(10, 10);
                btiles[1] = (int16_t)sh_tile_key(10, 9);
                btiles[2] = (int16_t)sh_tile_key(9, 10);
                sh_bot_route_init(&model->routes[model->route_count++], false, 5.0, btiles, 3);
            } else {
                /* Official Stronghold maps: orthogonal ground paths from (9,10) & (12,10) to (9,2) + air lane */
                static const int32_t sp_rows[2] = { 9, 12 };
                for (int32_t si = 0; si < 2 && model->route_count < SH_BOT_MAX_ROUTES; si++) {
                    int16_t tiles[SH_TILES];
                    int32_t tcnt = build_route_tiles_from_grid(grid, sp_rows[si], SH_BOARD_C1,
                                                               SH_BOARD_R0, SH_BOARD_C0, false, tiles);
                    sh_bot_route_init(&model->routes[model->route_count++], false, 1.2, tiles, tcnt);
                }
                /* Flying lane covering direct diagonal from spawn to blue box */
                if (model->route_count < SH_BOT_MAX_ROUTES) {
                    int16_t ftiles[SH_TILES];
                    int32_t ftcnt = build_route_tiles_from_grid(NULL, 10, SH_BOARD_C1,
                                                                SH_BOARD_R0, SH_BOARD_C0, true, ftiles);
                    sh_bot_route_init(&model->routes[model->route_count++], true, 0.9, ftiles, ftcnt);
                }
            }
        } else {
            /* Standard 4-lane routes from col 10 -> goal (SH_BOARD_R0, SH_BOARD_C0) */
            for (int32_t r = SH_BOARD_R0; r <= SH_BOARD_R1 && model->route_count < 4; r++) {
                int16_t tiles[SH_TILES];
                int32_t tcnt = build_route_tiles_from_grid(grid, r, SH_BOARD_C1,
                                                           SH_BOARD_R0, SH_BOARD_C0, true, tiles);
                sh_bot_route_init(&model->routes[model->route_count++], false, 1.0, tiles, tcnt);
            }
        }
    }
}

static int32_t bot_count_owned_copies(const ShMatchPlayer *p, int32_t chess_idx, uint8_t star) {
    int32_t n = 0;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (p->board[i].active && p->board[i].kind == SH_PIECE_CHESS &&
            p->board[i].chess_idx == chess_idx && p->board[i].star == star) n++;
    }
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (p->hand[i].active && p->hand[i].kind == SH_PIECE_CHESS &&
            p->hand[i].chess_idx == chess_idx && p->hand[i].star == star) n++;
    }
    for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) {
        if (p->bench[i].active && p->bench[i].kind == SH_PIECE_CHESS &&
            p->bench[i].chess_idx == chess_idx && p->bench[i].star == star) n++;
    }
    return n;
}

static int32_t bot_unit_power(const ShLiveMatch *lm, const ShMatchPlayer *p, const ShMatchUnit *u) {
    if (!u->active || u->kind != SH_PIECE_CHESS) return -1;
    int32_t cid = u->chess_idx;
    int32_t tier = 1;
    int32_t bond_bonus = 0;
    int32_t healer_bonus = 0;
    int32_t dup_penalty = 0;
    int32_t seat = (int32_t)(p - lm->match.players);

    /* Check if another board unit already holds the same chess_idx (duplicates don't add bonds) */
    bool has_board_dup = false;
    bool is_best_healer = false;
    const ShUnitDefEntry *ge_u = resolve_chess_def(lm, cid);
    bool is_healer = (ge_u && ge_u->profile.is_heal);
    int32_t best_healer_tier = -1;
    uint32_t best_healer_uid = 0u;
    for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
        const ShMatchUnit *bu = &p->board[bi];
        if (!bu->active || bu->kind != SH_PIECE_CHESS) continue;
        if (bu->uid != u->uid && bu->chess_idx == cid) {
            if (bu->star > u->star || (bu->star == u->star && bu->uid < u->uid)) {
                has_board_dup = true;
            }
        }
        if (is_healer) {
            const ShUnitDefEntry *bge = resolve_chess_def(lm, bu->chess_idx);
            if (bge && bge->profile.is_heal) {
                int32_t bt = (bu->chess_idx >= 0 && bu->chess_idx < lm->match.catalog->num_chess)
                                 ? (int32_t)lm->match.catalog->chess[bu->chess_idx].tier + (int32_t)bu->star * 3
                                 : 1;
                if (bt > best_healer_tier || (bt == best_healer_tier && bu->uid < best_healer_uid)) {
                    best_healer_tier = bt;
                    best_healer_uid = bu->uid;
                }
            }
        }
    }
    if (is_healer && (best_healer_uid == 0u || best_healer_uid == u->uid)) {
        is_best_healer = true;
    }

    if (cid >= 0 && cid < lm->match.catalog->num_chess) {
        const ShChessDef *def = &lm->match.catalog->chess[cid];
        tier = def->tier;
        if (!has_board_dup) {
            bool on_board_now = (u->r >= 0 && u->c >= 0);
            for (int32_t k = 0; k < def->bond_count && k < 4; k++) {
                uint8_t b = def->bonds[k];
                if (b < SH_MATCH_MAX_BONDS) {
                    if (p->bond_active_mask & (UINT32_C(1) << (uint32_t)b)) {
                        bond_bonus += (lm->data_store != NULL) ? 55 : 20;
                        if (lm->data_store != NULL && lm->rules_rt && lm->rules_catalog &&
                            seat >= 0 && seat < SH_MAX_PLAYER_CAPACITY) {
                            char btmp[32];
                            const char *bname = resolve_bond_id_str(lm, b, btmp);
                            int32_t rbi = bname ? sh_rules_find_bond(lm->rules_catalog, bname) : -1;
                            if (rbi >= 0 && rbi < SH_RULES_MAX_BONDS) {
                                int32_t lay = lm->rules_rt->seats[seat].layers[rbi];
                                /* Protect a unique board unit if removing it would break an active high-layer bond */
                                bool critical = false;
                                if (on_board_now && b < lm->match.catalog->num_bonds &&
                                    lm->match.catalog->bonds[b].threshold_cnt > 0) {
                                    uint8_t min_thr = lm->match.catalog->bonds[b].thresholds[0];
                                    if (p->bond_counts[b] <= min_thr) critical = true;
                                }
                                if (critical && lay > 0) {
                                    int32_t prot = lay * 3;
                                    if (prot > 340) prot = 340;
                                    bond_bonus += prot;
                                } else {
                                    bond_bonus += (lay > 300 ? 300 : lay) / 6;
                                }
                            }
                        }
                    } else if (p->bond_counts[b] > 0) {
                        bond_bonus += 18;
                    }
                }
            }
        } else if (lm->data_store != NULL) {
            dup_penalty = 340;
        }
    }
    if (lm->data_store != NULL) {
        if (is_best_healer && !has_board_dup) healer_bonus = 150;
        int32_t star_pts = (u->star >= 3) ? 900 : ((u->star == 2) ? 460 : 100);
        int32_t pw = star_pts + tier * 95 + (int32_t)u->item_count * 40 + bond_bonus + healer_bonus - dup_penalty;
        return pw < 1 ? 1 : pw;
    }
    return (int32_t)u->star * 120 + tier * 25 + (int32_t)u->item_count * 20 + bond_bonus;
}

static void bot_equip_loose_items(ShLiveMatch *lm, int32_t seat) {
    ShMatchPlayer *p = &lm->match.players[seat];
    for (int32_t pass = 0; pass < 2; pass++) {
        ShMatchUnit *arr = (pass == 0) ? p->hand : p->bench;
        int32_t cap = (pass == 0) ? SH_MATCH_HAND_SLOTS : SH_MATCH_BENCH_SLOTS;
        for (int32_t i = 0; i < cap; i++) {
            if (!arr[i].active || arr[i].kind != SH_PIECE_ITEM) continue;
            /* Find strongest board chess with open item slot */
            uint32_t best_uid = 0;
            int32_t best_pow = -1;
            for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
                const ShMatchUnit *bu = &p->board[bi];
                if (!bu->active || bu->kind != SH_PIECE_CHESS) continue;
                if (bu->item_count >= SH_MATCH_MAX_EQUIP) continue;
                int32_t pw = bot_unit_power(lm, p, bu);
                if (pw > best_pow) {
                    best_pow = pw;
                    best_uid = bu->uid;
                }
            }
            if (best_uid != 0) {
                equip_item_impl(lm, seat, arr[i].uid, best_uid, 0u);
            }
        }
    }
}

static bool bot_find_open_tile(const ShMatchPlayer *p, const ShGrid *grid,
                               bool ranged, bool is_boss_frontline,
                               int32_t *out_r, int32_t *out_c) {
    /* Normal rounds: chokepoint cols (4..6) cover converging paths; boss rounds: frontline cols (8,9,7) reach col-10 boss */
    static const int32_t boss_cols[9]   = { 8, 9, 7, 6, 5, 4, 3, 10, 2 };
    static const int32_t melee_cols[9]  = { 5, 4, 6, 7, 3, 8, 9, 10, 2 };
    static const int32_t ranged_cols[9] = { 4, 5, 3, 6, 7, 8, 9, 10, 2 };
    const int32_t *cols = is_boss_frontline ? boss_cols : (ranged ? ranged_cols : melee_cols);

    for (int32_t ci = 0; ci < 9; ci++) {
        int32_t c = cols[ci];
        for (int32_t r = SH_BOARD_R0; r <= SH_BOARD_R1; r++) {
            if (grid && !sh_grid_can_stand(grid, r, c, ranged)) continue;
            bool occupied = false;
            for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
                if (p->board[i].active && p->board[i].r == r && p->board[i].c == c) {
                    occupied = true;
                    break;
                }
            }
            if (!occupied) {
                *out_r = r;
                *out_c = c;
                return true;
            }
        }
    }
    return false;
}

static void bot_deploy_strongest_and_refine(ShLiveMatch *lm, int32_t seat, bool run_refine) {
    ShMatchPlayer *p = &lm->match.players[seat];
    const ShGrid *grid = get_active_grid(lm);
    bool is_boss_round = (lm->data_store != NULL) &&
                         ((lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active);
    bool is_stat_boss = is_boss_round && is_boss_stationary(lm);

    /* 1. Deploy strongest units from hand/bench up to deploy_cap (or swap weaker board units) */
    for (int32_t iter = 0; iter < SH_MATCH_HAND_SLOTS + SH_MATCH_BENCH_SLOTS; iter++) {
        uint32_t best_uid = 0;
        int32_t best_cid = -1;
        int32_t best_pow = -1;

        for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
            const ShMatchUnit *u = &p->hand[i];
            if (!u->active || u->kind != SH_PIECE_CHESS) continue;
            int32_t pw = bot_unit_power(lm, p, u);
            if (pw > best_pow) { best_pow = pw; best_uid = u->uid; best_cid = u->chess_idx; }
        }
        for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) {
            const ShMatchUnit *u = &p->bench[i];
            if (!u->active || u->kind != SH_PIECE_CHESS) continue;
            int32_t pw = bot_unit_power(lm, p, u);
            if (pw > best_pow) { best_pow = pw; best_uid = u->uid; best_cid = u->chess_idx; }
        }

        if (best_uid == 0) break;

        if (count_board_units_p(p) < p->deploy_cap) {
            int32_t tr = SH_BOARD_R0, tc = SH_BOARD_C0 + 2;
            if (!bot_find_open_tile(p, grid, chess_is_ranged(lm, best_cid), is_stat_boss, &tr, &tc)) break;
            if (sh_match_place_unit(&lm->match, seat, best_uid, tr, tc, SH_DIR_RIGHT) != SH_MATCH_OK) {
                break;
            }
        } else {
            /* Swap with weakest board unit if strictly stronger, preserving tile legality */
            bool best_ranged = chess_is_ranged(lm, best_cid);
            int32_t weak_idx = -1;
            int32_t weak_pow = best_pow;
            for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
                const ShMatchUnit *bu = &p->board[bi];
                if (!bu->active || bu->kind != SH_PIECE_CHESS) continue;
                int32_t pw = bot_unit_power(lm, p, bu);
                if (pw < weak_pow) {
                    if (!grid || sh_grid_can_stand(grid, bu->r, bu->c, best_ranged)) {
                        weak_pow = pw;
                        weak_idx = bi;
                    }
                }
            }
            if (weak_idx >= 0) {
                int32_t tr = p->board[weak_idx].r;
                int32_t tc = p->board[weak_idx].c;
                if (sh_match_place_unit(&lm->match, seat, best_uid, tr, tc, SH_DIR_RIGHT) != SH_MATCH_OK) {
                    break;
                }
            } else {
                /* Try recalling weakest overall unit and placing best_uid on a legal open tile */
                int32_t any_weak = -1;
                int32_t any_pow = best_pow;
                for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
                    const ShMatchUnit *bu = &p->board[bi];
                    if (!bu->active || bu->kind != SH_PIECE_CHESS) continue;
                    int32_t pw = bot_unit_power(lm, p, bu);
                    if (pw < any_pow) {
                        any_pow = pw;
                        any_weak = bi;
                    }
                }
                int32_t tr = SH_BOARD_R0, tc = SH_BOARD_C0 + 2;
                if (any_weak < 0 || !bot_find_open_tile(p, grid, best_ranged, is_stat_boss, &tr, &tc)) break;
                uint32_t weak_uid = p->board[any_weak].uid;
                if (sh_match_move_unit(&lm->match, seat, weak_uid, -1, -1, SH_DIR_RIGHT) != SH_MATCH_OK) break;
                if (sh_match_place_unit(&lm->match, seat, best_uid, tr, tc, SH_DIR_RIGHT) != SH_MATCH_OK) break;
            }
        }
    }

    /* 2. Equip any loose items onto strongest board units */
    bot_equip_loose_items(lm, seat);

    if (!run_refine) {
        sync_seat_bonds(lm, seat);
        return;
    }

    /* On stationary col-10 boss rounds, pull units forward into frontline cols (8,9,7,6) facing RIGHT */
    if (is_stat_boss) {
        for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
            ShMatchUnit *u = &p->board[bi];
            if (!u->active || u->kind != SH_PIECE_CHESS) continue;
            if (u->c < 7) {
                int32_t tr = u->r, tc = u->c;
                if (bot_find_open_tile(p, grid, chess_is_ranged(lm, u->chess_idx), true, &tr, &tc) && tc > u->c) {
                    u->r = (int8_t)tr;
                    u->c = (int8_t)tc;
                    u->dir = SH_DIR_RIGHT;
                }
            } else {
                u->dir = SH_DIR_RIGHT;
            }
        }
    } else if (is_boss_round) {
        /* Patrolling boss (boss_2/5/9): pull overly-forward units back to chokepoint cols (4..6) so they never get flanked */
        for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
            ShMatchUnit *u = &p->board[bi];
            if (!u->active || u->kind != SH_PIECE_CHESS) continue;
            if (u->c >= 8) {
                int32_t tr = u->r, tc = u->c;
                if (bot_find_open_tile(p, grid, chess_is_ranged(lm, u->chess_idx), false, &tr, &tc) && tc < u->c) {
                    u->r = (int8_t)tr;
                    u->c = (int8_t)tc;
                    u->dir = SH_DIR_RIGHT;
                }
            }
        }
    }

    /* 3. Contact-repaired formation refinement via sh_bot_refine_formation */
    int32_t board_slot_map[SH_BOT_MAX_UNITS];
    ShBotUnit orig_units[SH_BOT_MAX_UNITS];
    ShBotUnit refined_units[SH_BOT_MAX_UNITS];
    ShBotCandCtx cand_ctx;
    memset(&cand_ctx, 0, sizeof(cand_ctx));
    cand_ctx.lm = lm;
    cand_ctx.grid = grid;

    int32_t n_board = 0;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS && n_board < SH_BOT_MAX_UNITS; i++) {
        const ShMatchUnit *u = &p->board[i];
        if (!u->active || u->kind != SH_PIECE_CHESS) continue;
        int32_t cid = u->chess_idx;
        const ShUnitDefEntry *gd_e = resolve_chess_def(lm, cid);
        bool ranged = chess_is_ranged(lm, cid);
        const int32_t *rel_rc = gd_e ? gd_e->rel_range_rc
                                     : (ranged ? SH_DEFAULT_RANGED_RANGE : SH_DEFAULT_MELEE_RANGE);
        int32_t rel_cnt = gd_e ? gd_e->rel_range_count : (ranged ? 8 : 2);

        ShBotUnit *bu = &orig_units[n_board];
        memset(bu, 0, sizeof(*bu));
        bu->uid = (int32_t)u->uid;
        bu->key = (int16_t)sh_tile_key(u->r, u->c);
        bu->dir = u->dir;
        bu->kind = SH_KIND_OP;
        bu->is_heal = gd_e ? gd_e->profile.is_heal : false;
        bu->attacks = !bu->is_heal;
        bu->blocks = !ranged;
        bu->air = gd_e ? gd_e->profile.can_hit_fly : ranged;
        bu->ground = !ranged;
        double atk = gd_e ? gd_e->base.atk : (250.0 + 80.0 * (double)(u->star));
        double bat = (gd_e && gd_e->base.bat > 0.05) ? gd_e->base.bat : 1.0;
        bu->dps = (atk / bat) * (u->star >= 2 ? 1.5 : 1.0);
        sh_bot_build_cover(rel_rc, rel_cnt, u->r, u->c, (ShDir)u->dir, 0, bu->cover);

        cand_ctx.chess_idx[n_board] = (int16_t)cid;
        board_slot_map[n_board] = i;
        n_board++;
    }

    if (n_board > 0) {
        ShBotModel model;
        build_bot_route_model(lm, grid, &model);
        int32_t moves = sh_bot_refine_formation(&model, orig_units, n_board,
                                                bot_cand_fn, &cand_ctx, 2, refined_units);
        if (moves > 0) {
            lm->seats[seat].bot_refine_moves += moves;
            /* Apply refined non-overlapping tiles directly to board units */
            for (int32_t i = 0; i < n_board; i++) {
                ShMatchUnit *u = &p->board[board_slot_map[i]];
                int32_t nr = sh_tile_row(refined_units[i].key);
                int32_t nc = sh_tile_col(refined_units[i].key);
                if (nr >= SH_BOARD_R0 && nr <= SH_BOARD_R1 &&
                    nc >= SH_BOARD_C0 && nc <= SH_BOARD_C1) {
                    u->r = (int8_t)nr;
                    u->c = (int8_t)nc;
                    u->dir = refined_units[i].dir;
                }
            }
            sync_seat_bonds(lm, seat);
        }
    } else {
        sync_seat_bonds(lm, seat);
    }
}

static int32_t bot_count_hand_chess(const ShMatchPlayer *p) {
    int32_t n = 0;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (p->hand[i].active && p->hand[i].kind == SH_PIECE_CHESS) n++;
    }
    for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) {
        if (p->bench[i].active && p->bench[i].kind == SH_PIECE_CHESS) n++;
    }
    return n;
}

static bool bot_sell_weakest_hand_unit(ShLiveMatch *lm, int32_t seat, int32_t keep_chess_idx) {
    ShMatchPlayer *p = &lm->match.players[seat];
    uint32_t worst_uid = 0u;
    int32_t worst_score = 0x7fffffff;
    for (int32_t pass = 0; pass < 2; pass++) {
        const ShMatchUnit *arr = (pass == 0) ? p->hand : p->bench;
        int32_t cap = (pass == 0) ? SH_MATCH_HAND_SLOTS : SH_MATCH_BENCH_SLOTS;
        for (int32_t i = 0; i < cap; i++) {
            const ShMatchUnit *u = &arr[i];
            if (!u->active || u->kind != SH_PIECE_CHESS) continue;
            if (u->chess_idx == keep_chess_idx) continue;
            int32_t copies = bot_count_owned_copies(p, u->chess_idx, u->star);
            int32_t sc = bot_unit_power(lm, p, u) + (copies >= 2 ? 320 : 0);
            if (sc < worst_score) {
                worst_score = sc;
                worst_uid = u->uid;
            }
        }
    }
    if (worst_uid == 0u) return false;
    int32_t g0 = p->gold;
    if (sh_match_sell(&lm->match, seat, worst_uid) != SH_MATCH_OK) return false;
    if (lm->rules_rt) {
        ShRuleEvent sev;
        memset(&sev, 0, sizeof(sev));
        sev.round = lm->round;
        sev.kind = SH_PIECE_CHESS;
        sev.piece_uid = worst_uid;
        sev.gain = (p->gold > g0) ? (p->gold - g0) : 0;
        sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_SOLD, &sev);
        sync_seat_bonds(lm, seat);
    }
    return true;
}

/* Official Stronghold Protocol promotion rewardOffer:
 * Merging a chess grants a free pick-one offer of 3 distinct chess at tier = min(shop_level + 1, 6). */
static void bot_claim_merge_reward_offer(ShLiveMatch *lm, int32_t seat) {
    if (!lm || !lm->data_store) return;
    ShMatchPlayer *p = &lm->match.players[seat];
    const ShMatchCatalog *cat = lm->match.catalog;
    if (!cat || cat->num_chess <= 0) return;

    int32_t target_tier = p->level + 1;
    if (target_tier > SH_MAX_TIERS) target_tier = SH_MAX_TIERS;
    if (target_tier < 1) target_tier = 1;

    int32_t cands[3] = { -1, -1, -1 };
    int32_t n_cands = 0;

    for (int32_t oi = 0; oi < 3; oi++) {
        int32_t picked = -1;
        for (int32_t tt = target_tier; tt >= 1 && picked < 0; tt--) {
            /* Try up to 6 draws to avoid repeating an already-offered chess */
            for (int32_t att = 0; att < 6; att++) {
                ShPoolRollOpts ro;
                memset(&ro, 0, sizeof(ro));
                ro.exact_tier = tt;
                int32_t r = sh_shared_pool_roll(sh_match_pool_for(&lm->match, seat), &lm->match.rng_shop, &ro);
                if (r < 0 || r >= cat->num_chess) break;
                bool dup = false;
                for (int32_t j = 0; j < n_cands; j++) {
                    if (cands[j] == r) { dup = true; break; }
                }
                if (!dup) {
                    picked = r;
                    break;
                }
            }
        }
        if (picked >= 0) cands[n_cands++] = picked;
    }
    if (n_cands == 0) return;

    int32_t best_cid = cands[0];
    int32_t best_sc = -1;
    for (int32_t i = 0; i < n_cands; i++) {
        int32_t cid = cands[i];
        const ShChessDef *def = &cat->chess[cid];
        int32_t owned1 = bot_count_owned_copies(p, cid, 1);
        int32_t sc = (int32_t)def->tier * 40 + (owned1 >= 2 ? 400 : (owned1 == 1 ? 140 : 0));
        for (int32_t bk = 0; bk < def->bond_count && bk < 4; bk++) {
            uint8_t b = def->bonds[bk];
            if (b < SH_MATCH_MAX_BONDS) {
                if (p->bond_active_mask & (UINT32_C(1) << (uint32_t)b)) sc += 55;
                else if (p->bond_counts[b] > 0) sc += 30;
            }
        }
        if (sc > best_sc) { best_sc = sc; best_cid = cid; }
    }

    if (sh_shared_pool_take(sh_match_pool_for(&lm->match, seat), best_cid, 1, false) <= 0) return;

    ShMatchUnit *dst = NULL;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (!p->hand[i].active) { dst = &p->hand[i]; break; }
    }
    if (!dst) {
        for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) {
            if (!p->bench[i].active) { dst = &p->bench[i]; break; }
        }
    }
    if (!dst && bot_sell_weakest_hand_unit(lm, seat, best_cid)) {
        for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
            if (!p->hand[i].active) { dst = &p->hand[i]; break; }
        }
    }
    if (!dst) {
        sh_shared_pool_give(sh_match_pool_for(&lm->match, seat), best_cid, 1);
        return;
    }

    memset(dst, 0, sizeof(*dst));
    dst->uid = ++lm->match.next_uid;
    dst->chess_idx = (int16_t)best_cid;
    for (int32_t k = 0; k < SH_MATCH_MAX_EQUIP; k++) dst->items[k] = -1;
    dst->r = -1; dst->c = -1;
    dst->star = 1u;
    dst->dir = SH_DIR_RIGHT;
    dst->pool_copies = 1u;
    dst->kind = SH_PIECE_CHESS;
    dst->active = 1u;

    /* Check if the free reward chess completes a 3-of-a-kind merge */
    int32_t need = (cat->chess[best_cid].merge_count > 0) ? (int32_t)cat->chess[best_cid].merge_count : 3;
    ShMatchUnit *matches[4];
    int32_t mcnt = 0;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS && mcnt < need; i++) {
        if (p->board[i].active && p->board[i].kind == SH_PIECE_CHESS &&
            p->board[i].chess_idx == best_cid && p->board[i].star == 1u) {
            matches[mcnt++] = &p->board[i];
        }
    }
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS && mcnt < need; i++) {
        if (p->hand[i].active && p->hand[i].kind == SH_PIECE_CHESS &&
            p->hand[i].chess_idx == best_cid && p->hand[i].star == 1u) {
            matches[mcnt++] = &p->hand[i];
        }
    }
    for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS && mcnt < need; i++) {
        if (p->bench[i].active && p->bench[i].kind == SH_PIECE_CHESS &&
            p->bench[i].chess_idx == best_cid && p->bench[i].star == 1u) {
            matches[mcnt++] = &p->bench[i];
        }
    }
    if (mcnt >= need) {
        matches[0]->star = 2u;
        matches[0]->pool_copies = (uint8_t)need;
        for (int32_t mi = 1; mi < need; mi++) {
            for (int32_t k = 0; k < matches[mi]->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
                if (matches[0]->item_count < SH_MATCH_MAX_EQUIP) {
                    matches[0]->items[matches[0]->item_count++] = matches[mi]->items[k];
                }
            }
            clear_match_unit_slot(matches[mi]);
        }
        lm->seats[seat].merges++;
    }
    if (lm->rules_rt) {
        ShRuleEvent gev;
        memset(&gev, 0, sizeof(gev));
        gev.round = lm->round;
        gev.kind = SH_PIECE_CHESS;
        gev.def_idx = (int16_t)best_cid;
        gev.piece_uid = dst->uid;
        sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_GAIN, &gev);
        if (mcnt >= need) sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_MERGE, &gev);
    }
    sync_seat_bonds(lm, seat);
}

static bool bot_try_level_up(ShLiveMatch *lm, int32_t seat, int32_t gold_floor) {
    ShMatchPlayer *p = &lm->match.players[seat];
    const ShMatchCatalog *cat = lm->match.catalog;
    if (p->level >= SH_MAX_TIERS) return false;
    int32_t xp_cost = (cat->xp_per_buy > 0 && cat->xp_to_level[p->level + 1] > 0)
                          ? cat->xp_cost
                          : p->upgrade_price;
    if (p->gold < xp_cost) return false;
    if (p->gold - xp_cost < gold_floor && count_board_units_p(p) > 0) return false;
    int32_t g0 = p->gold;
    int32_t lvl0 = p->level;
    if (sh_match_buy_xp(&lm->match, seat) != SH_MATCH_OK) return false;
    int32_t spent = (g0 > p->gold) ? (g0 - p->gold) : 0;
    lm->seats[seat].gold_spent += spent;
    if (lm->rules_rt) {
        if (spent > 0) {
            ShRuleEvent sev;
            memset(&sev, 0, sizeof(sev));
            sev.round = lm->round;
            sev.amount = spent;
            sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_SPEND, &sev);
        }
        if (p->level > lvl0) {
            ShRuleEvent lev;
            memset(&lev, 0, sizeof(lev));
            lev.round = lm->round;
            lev.level = p->level;
            sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_LEVEL_UP, &lev);
        }
    }
    return true;
}

static void bot_prep_turn(ShLiveMatch *lm, int32_t seat) {
    ShMatchPlayer *p = &lm->match.players[seat];
    const ShMatchCatalog *cat = lm->match.catalog;
    bool real_sp = (lm->data_store != NULL);

    /* Determine interest floor: preserve 10/20/30 gold in synthetic mode; in real SP mode leftover gold is lost unless band keeps funds */
    int32_t target_board = real_sp ? (lm->round * 2) : (lm->round + 1);
    if (target_board > p->deploy_cap) target_board = p->deploy_cap;
    int32_t interest_step = cat->interest_step > 0 ? cat->interest_step : 10;
    int32_t gold_floor = 0;
    if (real_sp) {
        if (lm->rules_rt && sh_band_keeps_funds(lm->rules_rt, seat) && lm->round >= 2 && count_board_units_p(p) >= target_board) {
            gold_floor = 5;
        }
    } else if (lm->round >= 2 && count_board_units_p(p) >= target_board && p->hp > 10) {
        int32_t desired_tier = (lm->round >= 4) ? 2 : 1;
        gold_floor = desired_tier * interest_step;
    }

    /* In real SP mode, sell unneeded non-pair low-tier hand/bench clutter to reclaim +1g each for refreshes/carries */
    if (real_sp && lm->round >= 4 && count_board_units_p(p) >= p->deploy_cap) {
        int32_t min_bt = 99;
        for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
            if (p->board[bi].active && p->board[bi].kind == SH_PIECE_CHESS &&
                p->board[bi].chess_idx >= 0 && p->board[bi].chess_idx < cat->num_chess) {
                int32_t t = (int32_t)cat->chess[p->board[bi].chess_idx].tier;
                if (t < min_bt) min_bt = t;
            }
        }
        for (int32_t pass = 0; pass < 2; pass++) {
            const ShMatchUnit *arr = (pass == 0) ? p->hand : p->bench;
            int32_t cap = (pass == 0) ? SH_MATCH_HAND_SLOTS : SH_MATCH_BENCH_SLOTS;
            for (int32_t i = 0; i < cap; i++) {
                const ShMatchUnit *u = &arr[i];
                if (!u->active || u->kind != SH_PIECE_CHESS || u->star >= 2) continue;
                if (u->chess_idx < 0 || u->chess_idx >= cat->num_chess) continue;
                int32_t copies = bot_count_owned_copies(p, u->chess_idx, 1);
                int32_t ut = (int32_t)cat->chess[u->chess_idx].tier;
                if (copies == 1 && ut <= min_bt && ut <= 3) {
                    uint32_t uid = u->uid;
                    int32_t g0 = p->gold;
                    if (sh_match_sell(&lm->match, seat, uid) == SH_MATCH_OK && lm->rules_rt) {
                        ShRuleEvent sev;
                        memset(&sev, 0, sizeof(sev));
                        sev.round = lm->round;
                        sev.kind = SH_PIECE_CHESS;
                        sev.piece_uid = uid;
                        sev.gain = (p->gold > g0) ? (p->gold - g0) : 0;
                        sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_SOLD, &sev);
                    }
                }
            }
        }
        while (bot_count_hand_chess(p) > 7) {
            if (!bot_sell_weakest_hand_unit(lm, seat, -1)) break;
        }
    }

    /* 1. Buy XP when level lags behind target (official Stronghold Protocol pacing:
     *    - FUNNY (9 rounds): R2->lv2, R3->lv3, R6->lv4, R8->lv5 (cap lv5)
     *    - 14-round modes: R1-3->lv1, R4->lv2, R5-6->lv3, R7->lv4, R8-9->lv5 (stay lv5 so 3-of-a-kind merges yield FREE T6 rewardOffers; only lv6 when <= 4g) */
    int32_t desired_level = lm->round + 1;
    int32_t max_level_cost = 99;
    if (real_sp) {
        if (lm->boss_round <= 9) {
            if (lm->round <= 1)      { desired_level = 1; max_level_cost = 0; }
            else if (lm->round == 2) { desired_level = 2; max_level_cost = 2; }
            else if (lm->round <= 5) { desired_level = 3; max_level_cost = 3; }
            else if (lm->round <= 7) { desired_level = 4; max_level_cost = 5; }
            else                     { desired_level = 5; max_level_cost = 8; }
        } else {
            if (lm->round <= 3)      { desired_level = 1; max_level_cost = 1; }
            else if (lm->round == 4) { desired_level = 2; max_level_cost = 4; }
            else if (lm->round <= 6) { desired_level = 3; max_level_cost = 8; }
            else if (lm->round == 7) { desired_level = 4; max_level_cost = 10; }
            else if (lm->round <= 9) { desired_level = 5; max_level_cost = 11; }
            else                     { desired_level = 5; max_level_cost = 4; }
        }
    }
    if (desired_level > SH_MAX_TIERS) desired_level = SH_MAX_TIERS;
    while (p->level < desired_level) {
        if (real_sp) {
            if (count_board_units_p(p) < target_board && p->upgrade_price > 2) break;
            if (p->upgrade_price > max_level_cost) break;
        }
        if (!bot_try_level_up(lm, seat, gold_floor)) break;
    }

    /* 2. Shop buy & refresh loop */
    int32_t max_refreshes = real_sp ? 20 : 3;
    for (int32_t ref = 0; ref <= max_refreshes; ref++) {
        /* Buy best shop cards while affordable */
        for (int32_t buy_iter = 0; buy_iter < SH_MATCH_SHOP_SLOTS; buy_iter++) {
            int32_t best_slot = -1;
            int32_t best_score = 0;

            int32_t cur_board = count_board_units_p(p);
            int32_t cur_melee = 0;
            int32_t cur_healers = 0;
            int32_t weakest_board_tier = 99;
            int32_t total_items_owned = lm->seats[seat].items_equipped;
            for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
                if (p->board[bi].active && p->board[bi].kind == SH_PIECE_CHESS) {
                    int32_t cid = p->board[bi].chess_idx;
                    if (!chess_is_ranged(lm, cid)) cur_melee++;
                    const ShUnitDefEntry *ge = resolve_chess_def(lm, cid);
                    if (ge && ge->profile.is_heal) cur_healers++;
                    if (p->board[bi].star < 2 && cid >= 0 && cid < cat->num_chess) {
                        if ((int32_t)cat->chess[cid].tier < weakest_board_tier) {
                            weakest_board_tier = (int32_t)cat->chess[cid].tier;
                        }
                    }
                }
            }

            for (int32_t sl = 0; sl < SH_MATCH_SHOP_SLOTS; sl++) {
                const ShShopSlot *s = &p->shop[sl];
                if (s->kind == SH_SLOT_EMPTY || s->bought || s->chess_idx < 0) continue;
                if (p->gold < s->price) continue;

                int32_t score = 0;
                if (s->kind == SH_SLOT_CHESS && s->chess_idx < cat->num_chess) {
                    const ShChessDef *def = &cat->chess[s->chess_idx];
                    int32_t owned1 = bot_count_owned_copies(p, s->chess_idx, 1);
                    int32_t owned2 = bot_count_owned_copies(p, s->chess_idx, 2);
                    int32_t need_merge = (def->merge_count > 0) ? (int32_t)def->merge_count : 3;
                    bool completes_merge = (owned1 >= need_merge - 1);

                    /* Compute bond synergy first */
                    int32_t bond_syn = 0;
                    bool activates_bond = false;
                    for (int32_t bk = 0; bk < def->bond_count && bk < 4; bk++) {
                        uint8_t b = def->bonds[bk];
                        if (b < SH_MATCH_MAX_BONDS) {
                            if (p->bond_active_mask & (UINT32_C(1) << (uint32_t)b)) {
                                bond_syn += real_sp ? 40 : 20;
                            } else if (p->bond_counts[b] > 0) {
                                bond_syn += real_sp ? 25 : 20;
                            }
                            if (b < cat->num_bonds && cat->bonds[b].threshold_cnt > 0) {
                                for (uint8_t ti = 0; ti < cat->bonds[b].threshold_cnt && ti < 4u; ti++) {
                                    if (p->bond_counts[b] + 1 == cat->bonds[b].thresholds[ti]) {
                                        bond_syn += real_sp ? 75 : 30;
                                        activates_bond = true;
                                    }
                                }
                            }
                        }
                    }

                    if (real_sp) {
                        const ShUnitDefEntry *sge = resolve_chess_def(lm, s->chess_idx);
                        bool is_healer = (sge && sge->profile.is_heal);
                        bool need_healer = (cur_healers == 0 && is_healer && lm->round >= 3);
                        bool strong_upgrade = (weakest_board_tier < 99 &&
                                               ((int32_t)def->tier >= weakest_board_tier + 2 ||
                                                ((int32_t)def->tier >= 5 && weakest_board_tier <= 4)));
                        /* Check if this chess is already on board (worth pairing for 2-star!) */
                        bool on_board = false;
                        for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
                            if (p->board[bi].active && p->board[bi].kind == SH_PIECE_CHESS &&
                                p->board[bi].chess_idx == s->chess_idx && p->board[bi].star == 1u) {
                                on_board = true;
                                break;
                            }
                        }
                        bool good_pair = (owned1 == 1) && (on_board || (int32_t)def->tier >= (lm->round >= 7 ? 3 : 1));

                        /* Once board is full, save gold for refreshes unless merging, pairing a board/high-tier unit,
                         * strong tier jump (+2 or T5/T6 carry), activating a bond, or filling missing healer */
                        if (cur_board >= p->deploy_cap && lm->round >= 4 &&
                            !completes_merge && !good_pair && !strong_upgrade &&
                            !activates_bond && !need_healer) {
                            continue;
                        }
                        score = 10 + (int32_t)def->tier * 34 + bond_syn;
                        if (completes_merge) score += 520 + (int32_t)def->tier * 45;
                        else if (good_pair) score += 175 + (int32_t)def->tier * 20;
                        if (owned2 >= 2 && completes_merge) score += 260;
                        if (cur_board < p->deploy_cap) score += 80;
                        if (need_healer) score += 120;
                    } else {
                        score = 15 + (int32_t)def->tier * 12 + bond_syn;
                        if (owned1 >= 2) score += 130;      /* immediate 3-of-a-kind star-up! */
                        else if (owned1 == 1) score += 45;  /* forms a pair */
                        if (owned2 >= 2 && owned1 >= 2) score += 150; /* cascading 3-star! */
                    }

                    /* Frontline blocker priority */
                    if (cur_melee < (real_sp ? 3 : 2) && !chess_is_ranged(lm, s->chess_idx)) score += 45;

                    /* Enforce gold floor unless completing a merge or filling board */
                    bool urgent = completes_merge || (cur_board < target_board);
                    if (!urgent && (p->gold - s->price) < gold_floor) continue;
                } else if (s->kind == SH_SLOT_ITEM) {
                    if (real_sp) {
                        if (lm->round >= 6 && cur_board >= p->deploy_cap && (p->gold - s->price) >= gold_floor) {
                            int32_t itier = 1;
                            bool gives_bond = false;
                            if (s->chess_idx >= 0 && s->chess_idx < lm->data_store->item_count) {
                                const ShItemDef *idef = &lm->data_store->items[s->chess_idx];
                                itier = idef->tier;
                                gives_bond = (idef->give_bond_id[0] != '\0');
                            }
                            if ((total_items_owned < 3 && itier >= 3) || (gives_bond && total_items_owned < 5)) {
                                score = 15 + itier * 8 + (gives_bond ? 45 : 0);
                            }
                        }
                    } else if (cur_board > 0 && (p->gold - s->price) >= gold_floor + 2) {
                        score = 22;
                    }
                }

                if (score > best_score) {
                    best_score = score;
                    best_slot = sl;
                }
            }

            if (best_slot < 0) break;
            int32_t g0 = p->gold;
            int32_t e0 = count_elite_units_p(p);
            uint8_t bkind = (p->shop[best_slot].kind == SH_SLOT_ITEM) ? SH_PIECE_ITEM : SH_PIECE_CHESS;
            int16_t bdef = p->shop[best_slot].chess_idx;
            ShMatchErr berr = sh_match_shop_buy(&lm->match, seat, best_slot);
            if (berr == SH_MATCH_ERR_HAND_FULL && real_sp) {
                if (bot_sell_weakest_hand_unit(lm, seat, bkind == SH_PIECE_CHESS ? bdef : -1)) {
                    berr = sh_match_shop_buy(&lm->match, seat, best_slot);
                }
            }
            if (berr != SH_MATCH_OK) break;
            int32_t spent = (g0 > p->gold) ? (g0 - p->gold) : 0;
            lm->seats[seat].gold_spent += spent;
            bool merged = (count_elite_units_p(p) > e0);
            if (merged) lm->seats[seat].merges++;
            if (lm->rules_rt) {
                ShRuleEvent bev;
                memset(&bev, 0, sizeof(bev));
                bev.round = lm->round;
                bev.kind = bkind;
                bev.def_idx = bdef;
                bev.slot_idx = best_slot;
                bev.piece_uid = lm->match.next_uid;
                sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_BUY, &bev);
                if (spent > 0) {
                    ShRuleEvent sev;
                    memset(&sev, 0, sizeof(sev));
                    sev.round = lm->round;
                    sev.amount = spent;
                    sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_SPEND, &sev);
                }
                sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_GAIN, &bev);
                if (merged) sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_MERGE, &bev);
                sync_seat_bonds(lm, seat);
            }
            if (real_sp && merged) {
                bot_claim_merge_reward_offer(lm, seat);
            }
            if (real_sp && bkind == SH_PIECE_CHESS) {
                /* Deploy stronger chess immediately (without full formation refine) so board & bonds stay current */
                bot_deploy_strongest_and_refine(lm, seat, false);
            }
        }

        /* In real SP mode, try upgrading shop after buying if board is filled and upgrade is discounted */
        if (real_sp && p->level < desired_level && p->upgrade_price <= max_level_cost &&
            count_board_units_p(p) >= target_board) {
            (void)bot_try_level_up(lm, seat, gold_floor);
        }

        /* Refresh if worthwhile and within gold floor */
        int32_t ref_cost = (p->free_refreshes > 0) ? 0 : cat->refresh_price;
        bool need_units = count_board_units_p(p) < target_board;
        if (ref < max_refreshes &&
            (p->gold - ref_cost >= gold_floor + 2 ||
             (need_units && p->gold >= ref_cost + 1) ||
             (real_sp && p->free_refreshes > 0))) {
            int32_t g0 = p->gold;
            if (sh_match_shop_refresh(&lm->match, seat, false, false) != SH_MATCH_OK) break;
            lm->seats[seat].refreshes++;
            int32_t spent = (g0 > p->gold) ? (g0 - p->gold) : 0;
            lm->seats[seat].gold_spent += spent;
            if (lm->rules_rt) {
                ShRuleEvent rev;
                memset(&rev, 0, sizeof(rev));
                rev.round = lm->round;
                sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_REFRESH, &rev);
                if (spent > 0) {
                    ShRuleEvent sev;
                    memset(&sev, 0, sizeof(sev));
                    sev.round = lm->round;
                    sev.amount = spent;
                    sh_match_rules_dispatch(lm->rules_rt, seat, SH_RHOOK_SPEND, &sev);
                }
            }
        } else {
            break;
        }
    }

    /* 3. Deploy strongest units, equip items, and run sh_bot_refine_formation */
    bot_deploy_strongest_and_refine(lm, seat, true);

    /* 4. Mark bot ready */
    p->ready = 1;
    mark_dirty_seat(lm, seat, true);
}

int32_t sh_live_match_run_bots(ShLiveMatch *lm, int64_t now_ms) {
    (void)now_ms;
    if (!lm) return 0;
    int32_t acted = 0;

    for (int32_t s = 0; s < lm->match.num_players; s++) {
        ShMatchPlayer *p = &lm->match.players[s];
        ShLiveSeat *ls = &lm->seats[s];
        if ((!p->is_bot && !ls->autoplay) || !seat_alive(lm, s)) continue;

        switch (lm->phase) {
            case SH_PHASE_INFO_CHECK:
                if (!p->ready) {
                    p->ready = 1;
                    mark_dirty_seat(lm, s, true);
                    acted++;
                }
                break;

            case SH_PHASE_BAND_DRAFT:
                if (ls->band_id < 0) {
                    if (lm->ai_picks_last && !all_alive_humans_picked_band(lm) &&
                        !(lm->phase_deadline_ms > 0 && now_ms >= lm->phase_deadline_ms)) {
                        break;
                    }
                    int32_t nb = lm->cfg.num_bands > 0 ? lm->cfg.num_bands : 1;
                    int32_t bpick = sh_rng_int(&lm->match.rng_misc, nb);
                    const char *chosen_str = NULL;
                    if (lm->seat_bot_bands[s][0] != '\0' &&
                        !live_band_taken(lm, lm->seat_bot_bands[s], s)) {
                        chosen_str = lm->seat_bot_bands[s];
                        if (lm->rules_catalog) {
                            int32_t rbi = sh_rules_find_band(lm->rules_catalog, chosen_str);
                            if (rbi >= 0) bpick = rbi;
                        }
                    }
                    if (!chosen_str && lm->rules_catalog && lm->rules_catalog->band_count > 0) {
                        int32_t rnb = lm->rules_catalog->band_count;
                        int32_t start = sh_rng_int(&lm->match.rng_misc, rnb);
                        for (int32_t k = 0; k < rnb; k++) {
                            const char *cand = lm->rules_catalog->bands[(start + k) % rnb].band_id;
                            if (!live_band_taken(lm, cand, s)) {
                                chosen_str = cand;
                                bpick = (start + k) % rnb;
                                break;
                            }
                        }
                    }
                    apply_seat_band(lm, s, bpick, chosen_str);
                    p->ready = 1;
                    mark_dirty_seat(lm, s, true);
                    acted++;
                }
                break;

            case SH_PHASE_CUSTOM_CHECK:
                if (!ls->diy_bring_confirmed) {
                    ls->diy_bring_confirmed = true;
                    copy_str_bounded(ls->diy_bring_json, sizeof(ls->diy_bring_json), "[]");
                    mark_dirty_seat(lm, s, true);
                    acted++;
                }
                break;

            case SH_PHASE_SP_DRAFT:
                if (ls->sp_id < 0) {
                    /* Respect humans_first: wait for alive non-autoplay humans to pick before bots claim cards */
                    bool human_pending = false;
                    for (int32_t hs = 0; hs < lm->match.num_players; hs++) {
                        if (seat_alive(lm, hs) && !lm->match.players[hs].is_bot &&
                            !lm->seats[hs].autoplay && lm->seats[hs].sp_id < 0) {
                            human_pending = true;
                            break;
                        }
                    }
                    if (!human_pending || (lm->phase_deadline_ms > 0 && now_ms >= lm->phase_deadline_ms)) {
                        live_sp_auto_pick_seat(lm, s);
                        mark_dirty_seat(lm, s, true);
                        acted++;
                    }
                }
                break;

            case SH_PHASE_PREP:
                if (!p->ready) {
                    bot_prep_turn(lm, s);
                    acted++;
                }
                break;

            default:
                break;
        }
    }
    return acted;
}

/* =========================================================================
 * Direct Wire-Exact JSON Emitters (m.public / m.private / b.start / m.result)
 * ========================================================================= */

static void emit_bond_array(ShJsonBuf *jb, const ShLiveMatch *lm, const ShMatchPlayer *p,
                            bool full, bool active_only) {
    int32_t seat = (int32_t)(p - lm->match.players);
    if (seat < 0 || seat >= SH_MAX_PLAYER_CAPACITY) seat = -1;
    jbuf_char(jb, '[');
    int32_t nb = lm->match.catalog ? lm->match.catalog->num_bonds : 0;
    if (nb > SH_MATCH_MAX_BONDS) nb = SH_MATCH_MAX_BONDS;
    bool first_b = true;
    for (int32_t b = 0; b < nb; b++) {
        uint8_t cnt = p->bond_counts[b];
        bool active = (p->bond_active_mask & (UINT32_C(1) << (uint32_t)b)) != 0u;
        char btmp[32];
        const char *bid_str = resolve_bond_id_str(lm, b, btmp);
        int32_t layers = 0;
        int32_t temp_layers = 0;
        if (seat >= 0 && lm->rules_rt && lm->rules_catalog) {
            int32_t rbi = sh_rules_find_bond(lm->rules_catalog, bid_str);
            if (rbi >= 0 && rbi < SH_RULES_MAX_BONDS) {
                layers = lm->rules_rt->seats[seat].layers[rbi];
                temp_layers = lm->rules_rt->seats[seat].temp_layers[rbi];
            }
        }
        if (cnt == 0 && !active && layers == 0 && temp_layers == 0) continue;
        if (active_only && !active && layers == 0 && temp_layers == 0) continue;
        if (!first_b) jbuf_char(jb, ',');
        first_b = false;

        int32_t tier = calc_bond_tier(lm->match.catalog, b, cnt, active);

        JBUF_LIT(jb, "{\"bondId\":");
        jbuf_str(jb, bid_str);
        JBUF_LIT(jb, ",\"id\":");
        jbuf_i64(jb, b);
        JBUF_LIT(jb, ",\"count\":");
        jbuf_u64(jb, cnt);
        JBUF_LIT(jb, ",\"active\":");
        jbuf_bool(jb, active);
        JBUF_LIT(jb, ",\"tier\":");
        jbuf_i64(jb, tier);
        JBUF_LIT(jb, ",\"layers\":");
        jbuf_i64(jb, layers);
        if (temp_layers > 0) {
            JBUF_LIT(jb, ",\"tempLayers\":");
            jbuf_i64(jb, temp_layers);
        }
        if (full && lm->match.catalog && b < lm->match.catalog->num_bonds) {
            const ShBondDef *bd = &lm->match.catalog->bonds[b];
            JBUF_LIT(jb, ",\"thresholds\":[");
            for (uint8_t k = 0; k < bd->threshold_cnt && k < 4u; k++) {
                if (k > 0u) jbuf_char(jb, ',');
                jbuf_u64(jb, bd->thresholds[k]);
            }
            JBUF_LIT(jb, "],\"countsHand\":");
            jbuf_bool(jb, bd->count_mode == SH_BOND_MODE_BOARD_AND_DECK);
        }
        jbuf_char(jb, '}');
    }
    jbuf_char(jb, ']');
}

static void emit_piece_obj(ShJsonBuf *jb, const ShLiveMatch *lm, int32_t seat,
                           const ShMatchUnit *u, bool include_pos) {
    const ShMatchCatalog *cat = lm->match.catalog;
    bool is_item = (u->kind == SH_PIECE_ITEM);
    char id_tmp[32];
    const char *id_str = is_item
                             ? resolve_item_id_str(lm, u->chess_idx, id_tmp)
                             : resolve_chess_id_str(lm, u->chess_idx, id_tmp);
    const char *char_id_str = NULL;
    if (!is_item && lm->data_store && id_str && id_str[0]) {
        int32_t dci = sh_data_find_chess(lm->data_store, id_str);
        if (dci >= 0) {
            if (u->star >= 2 && lm->data_store->chess[dci].golden_id[0] != '\0') {
                id_str = lm->data_store->chess[dci].golden_id;
            }
            if (lm->data_store->chess[dci].char_id[0] != '\0') {
                char_id_str = lm->data_store->chess[dci].char_id;
            }
        }
    }
    int32_t tier = 1;
    if (is_item) {
        if (u->chess_idx >= 0 && u->chess_idx < lm->match.item_pool.num_items) {
            tier = lm->match.item_pool.tier[u->chess_idx];
        }
    } else if (cat && u->chess_idx >= 0 && u->chess_idx < cat->num_chess) {
        tier = cat->chess[u->chess_idx].tier;
    }

    JBUF_LIT(jb, "{\"uid\":");
    jbuf_u64(jb, u->uid);
    JBUF_LIT(jb, ",\"kind\":");
    jbuf_str(jb, is_item ? "item" : "chess");
    JBUF_LIT(jb, ",\"id\":");
    jbuf_str(jb, id_str);
    if (!is_item && char_id_str) {
        char skin_buf[64];
        if (lm_seat_skin_for(lm, seat, char_id_str, skin_buf, sizeof(skin_buf))) {
            JBUF_LIT(jb, ",\"skinId\":");
            jbuf_str(jb, skin_buf);
        }
    }
    JBUF_LIT(jb, ",\"chessIdx\":");
    jbuf_i64(jb, u->chess_idx);
    JBUF_LIT(jb, ",\"golden\":");
    jbuf_bool(jb, u->star >= 2);
    JBUF_LIT(jb, ",\"tier\":");
    jbuf_i64(jb, tier);
    JBUF_LIT(jb, ",\"star\":");
    jbuf_u64(jb, u->star);
    if (include_pos) {
        JBUF_LIT(jb, ",\"row\":");
        jbuf_i64(jb, u->r);
        JBUF_LIT(jb, ",\"col\":");
        jbuf_i64(jb, u->c);
        JBUF_LIT(jb, ",\"r\":");
        jbuf_i64(jb, u->r);
        JBUF_LIT(jb, ",\"c\":");
        jbuf_i64(jb, u->c);
        JBUF_LIT(jb, ",\"dir\":");
        jbuf_str(jb, dir_name(u->dir));
        JBUF_LIT(jb, ",\"dirIdx\":");
        jbuf_u64(jb, u->dir);
    }
    JBUF_LIT(jb, ",\"items\":[");
    if (!is_item) {
        for (int32_t k = 0; k < u->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
            if (k > 0) jbuf_char(jb, ',');
            char itmp[32];
            const char *iid_str = resolve_item_id_str(lm, u->items[k], itmp);
            JBUF_LIT(jb, "{\"uid\":");
            jbuf_u64(jb, (uint64_t)SH_EQUIP_UID_BASE + (uint64_t)u->uid * 10u + (uint64_t)(k + 1));
            JBUF_LIT(jb, ",\"id\":");
            jbuf_str(jb, iid_str);
            JBUF_LIT(jb, ",\"itemIdx\":");
            jbuf_i64(jb, u->items[k]);
            jbuf_char(jb, '}');
        }
    }
    JBUF_LIT(jb, "],\"count\":1,\"ownerUid\":null}");
}

static void emit_unit_array(ShJsonBuf *jb, const ShLiveMatch *lm, int32_t seat,
                            const ShMatchUnit *arr, int32_t cap,
                            bool include_pos, int32_t min_padded_len) {
    jbuf_char(jb, '[');
    int32_t emitted = 0;
    for (int32_t i = 0; i < cap; i++) {
        const ShMatchUnit *u = &arr[i];
        if (!u->active) continue;
        if (emitted > 0) jbuf_char(jb, ',');
        emit_piece_obj(jb, lm, seat, u, include_pos);
        emitted++;
    }
    while (emitted < min_padded_len) {
        if (emitted > 0) jbuf_char(jb, ',');
        JBUF_LIT(jb, "null");
        emitted++;
    }
    jbuf_char(jb, ']');
}

/* Fixed 10-slot indexed hand emitter preserving exact slot positions 0..9. */
static void emit_temp_array(ShJsonBuf *jb, const ShLiveMatch *lm, int32_t seat, const ShMatchPlayer *p) {
    const int32_t temp_len = 5;
    jbuf_char(jb, '[');
    for (int32_t i = 0; i < temp_len; i++) {
        if (i > 0) jbuf_char(jb, ',');
        if (i < SH_MATCH_BENCH_SLOTS && p->bench[i].active) {
            emit_piece_obj(jb, lm, seat, &p->bench[i], false);
        } else {
            JBUF_LIT(jb, "null");
        }
    }
    jbuf_char(jb, ']');
}

static void emit_hand_array(ShJsonBuf *jb, const ShLiveMatch *lm, int32_t seat, const ShMatchPlayer *p) {
    const int32_t hand_len = 10;
    jbuf_char(jb, '[');
    for (int32_t i = 0; i < hand_len; i++) {
        if (i > 0) jbuf_char(jb, ',');
        if (i < SH_MATCH_HAND_SLOTS && p->hand[i].active) {
            emit_piece_obj(jb, lm, seat, &p->hand[i], false);
        } else {
            JBUF_LIT(jb, "null");
        }
    }
    /* Append any overflow active units beyond slot 9 if present */
    for (int32_t i = hand_len; i < SH_MATCH_HAND_SLOTS; i++) {
        if (p->hand[i].active) {
            jbuf_char(jb, ',');
            emit_piece_obj(jb, lm, seat, &p->hand[i], false);
        }
    }
    jbuf_char(jb, ']');
}

typedef struct NextEnemyPreviewRow {
    char    enemy_key[64];
    int32_t count;
    bool    upper_gate;
    double  time;
    bool    fly;
    bool    elite;
    bool    boss;
    bool    is_bounty;
    int32_t start_r;
    int32_t start_c;
} NextEnemyPreviewRow;

static void emit_next_enemies_array(ShJsonBuf *jb, const ShLiveMatch *lm, int32_t seat) {
    jbuf_char(jb, '[');
    if (!lm || !seat_valid(lm, seat) || !seat_alive(lm, seat)) {
        jbuf_char(jb, ']');
        return;
    }
    if (lm->phase != SH_PHASE_ROUND_START && lm->phase != SH_PHASE_SP_DRAFT &&
        lm->phase != SH_PHASE_PREP && !sh_phase_is_combat(lm->phase)) {
        jbuf_char(jb, ']');
        return;
    }

    bool is_boss = (lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active;
    const ShWaveTemplate *wt = NULL;
    if (is_boss && lm->boss_wave) {
        wt = lm->boss_wave;
    } else if (lm->cfg.round_waves && lm->round >= 1 &&
               lm->round <= lm->cfg.round_wave_count &&
               lm->cfg.round_waves[lm->round - 1] != NULL) {
        wt = lm->cfg.round_waves[lm->round - 1];
    } else if (!is_boss && lm->shared_wave) {
        wt = lm->shared_wave;
    }

    NextEnemyPreviewRow rows[64];
    int32_t n_rows = 0;

    if (wt && wt->count > 0) {
        for (int32_t i = 0; i < wt->count; i++) {
            const ShSpawnEntry *se = &wt->entries[i];
            const ShEnemyDef *ed = (lm->data_store && se->def_id >= 0 &&
                                    se->def_id < lm->data_store->enemy_count)
                                       ? &lm->data_store->enemies[se->def_id]
                                       : NULL;
            char key_buf[64];
            const char *ekey = NULL;
            bool fly = (se->motion == SH_MOTION_FLY);
            bool boss = se->is_boss;
            bool elite = (se->base.rank == SH_RANK_ELITE) || boss;

            if (ed && ed->key[0] != '\0') {
                ekey = ed->key;
                fly = (ed->motion == SH_MOTION_FLY) || ((ed->ability_flags & SH_EAB_FLY) != 0u);
                boss = se->is_boss || (ed->rank == SH_RANK_BOSS);
                elite = (ed->rank == SH_RANK_ELITE) || boss;
            } else {
                ShJsonBuf kb;
                jbuf_init(&kb, key_buf, sizeof(key_buf));
                JBUF_LIT(&kb, "enemy_");
                jbuf_i64(&kb, se->def_id);
                jbuf_finish(&kb);
                ekey = key_buf;
            }

            int32_t sr = (int32_t)floor(se->y + 0.5);
            int32_t sc = (int32_t)floor(se->x + 0.5);
            bool upper = (sr + (is_boss ? 13 : 6)) >= 18;

            /* Group entries matching previous row (same enemyKey, gate, boss) */
            if (n_rows > 0 &&
                strcmp(rows[n_rows - 1].enemy_key, ekey) == 0 &&
                rows[n_rows - 1].upper_gate == upper &&
                rows[n_rows - 1].boss == boss &&
                !rows[n_rows - 1].is_bounty) {
                rows[n_rows - 1].count++;
            } else if (n_rows < 64) {
                NextEnemyPreviewRow *r = &rows[n_rows++];
                memset(r, 0, sizeof(*r));
                copy_str_bounded(r->enemy_key, sizeof(r->enemy_key), ekey);
                r->count = 1;
                r->upper_gate = upper;
                r->time = se->time > 0.0 ? se->time : 0.0;
                r->fly = fly;
                r->elite = elite;
                r->boss = boss;
                r->is_bounty = false;
                r->start_r = sr;
                r->start_c = sc;
            }
        }
    }

    if (lm->rules_rt && seat >= 0 && seat < SH_MAX_PLAYER_CAPACITY) {
        const ShRulesSeatState *rst = &lm->rules_rt->seats[seat];
        for (int32_t bi = 0; bi < rst->bounty_count && n_rows < 64; bi++) {
            const ShActiveBounty *ab = &rst->bounties[bi];
            if (ab->card.enemy_key[0] == '\0') continue;
            NextEnemyPreviewRow *r = &rows[n_rows++];
            memset(r, 0, sizeof(*r));
            copy_str_bounded(r->enemy_key, sizeof(r->enemy_key), ab->card.enemy_key);
            r->count = ab->card.count > 0 ? ab->card.count : 1;
            r->upper_gate = false;
            r->time = 3.0;
            r->elite = true;
            r->boss = false;
            r->is_bounty = true;
            if (lm->data_store) {
                int32_t ei = sh_data_find_enemy(lm->data_store, ab->card.enemy_key);
                if (ei >= 0) {
                    const ShEnemyDef *ed = &lm->data_store->enemies[ei];
                    r->fly = (ed->motion == SH_MOTION_FLY) || ((ed->ability_flags & SH_EAB_FLY) != 0u);
                }
            }
        }
    }

    for (int32_t i = 0; i < n_rows; i++) {
        if (i > 0) jbuf_char(jb, ',');
        const NextEnemyPreviewRow *r = &rows[i];
        JBUF_LIT(jb, "{\"enemyKey\":");
        jbuf_str(jb, r->enemy_key);
        JBUF_LIT(jb, ",\"count\":");
        jbuf_i64(jb, r->count);
        JBUF_LIT(jb, ",\"gate\":");
        jbuf_str(jb, r->upper_gate ? "upper" : "lower");
        JBUF_LIT(jb, ",\"t\":");
        jbuf_f3(jb, r->time);
        JBUF_LIT(jb, ",\"fly\":");
        jbuf_bool(jb, r->fly);
        JBUF_LIT(jb, ",\"elite\":");
        jbuf_bool(jb, r->elite);
        JBUF_LIT(jb, ",\"boss\":");
        jbuf_bool(jb, r->boss);
        JBUF_LIT(jb, ",\"source\":");
        jbuf_str(jb, r->is_bounty ? "bounty" : "wave");
        JBUF_LIT(jb, ",\"tag\":");
        if (r->boss) jbuf_str(jb, "boss");
        else if (r->is_bounty) jbuf_str(jb, "bounty");
        else JBUF_LIT(jb, "null");
        if (r->boss) {
            JBUF_LIT(jb, ",\"start\":[");
            jbuf_i64(jb, r->start_r);
            jbuf_char(jb, ',');
            jbuf_i64(jb, r->start_c);
            jbuf_char(jb, ']');
        }
        jbuf_char(jb, '}');
    }
    jbuf_char(jb, ']');
}

static void emit_layer_forecast_obj(ShJsonBuf *jb, const ShLiveMatch *lm, int32_t seat) {
    JBUF_LIT(jb, "{\"bonds\":{");
    if (lm && seat_valid(lm, seat) && lm->match.catalog) {
        const ShMatchPlayer *p = &lm->match.players[seat];
        int32_t nb = lm->match.catalog->num_bonds;
        if (nb > SH_MATCH_MAX_BONDS) nb = SH_MATCH_MAX_BONDS;
        /* Check if deputShip (助力) is active: tier 1 => +2, tier 2+ => +4 to every active bond */
        int32_t deput_bonus = 0;
        for (int32_t b = 0; b < nb; b++) {
            if ((p->bond_active_mask & (UINT32_C(1) << (uint32_t)b)) == 0u) continue;
            char btmp[32];
            const char *bid = resolve_bond_id_str(lm, b, btmp);
            if (strcmp(bid, "deputShip") == 0) {
                int32_t tr = calc_bond_tier(lm->match.catalog, b, p->bond_counts[b], true);
                deput_bonus = (tr >= 2) ? 4 : 2;
                break;
            }
        }
        if (deput_bonus > 0) {
            bool first_b = true;
            for (int32_t b = 0; b < nb; b++) {
                if ((p->bond_active_mask & (UINT32_C(1) << (uint32_t)b)) == 0u) continue;
                char btmp[32];
                const char *bid = resolve_bond_id_str(lm, b, btmp);
                if (!first_b) jbuf_char(jb, ',');
                first_b = false;
                jbuf_str(jb, bid);
                JBUF_LIT(jb, ":{\"n\":");
                jbuf_i64(jb, deput_bonus);
                JBUF_LIT(jb, ",\"sources\":[{\"kind\":\"bond\",\"id\":\"deputShip\",\"n\":");
                jbuf_i64(jb, deput_bonus);
                JBUF_LIT(jb, "}]}");
            }
        }
    }
    JBUF_LIT(jb, "},\"random\":false,\"randomSources\":[],\"partial\":false}");
}

static void emit_battle_rect_json(ShJsonBuf *jb, ShBattleKind kind) {
    int32_t r0 = 9, r1 = 12, c0 = 0, c1 = 10;
    if (kind == SH_BATTLE_BOSS || kind == SH_BATTLE_HIDDEN) {
        r0 = 0; r1 = 5; c0 = 0; c1 = 20;
    } else if (kind == SH_BATTLE_UNITE) {
        r0 = 9; r1 = 12; c0 = 0; c1 = 20;
    }
    JBUF_LIT(jb, "{\"r0\":");
    jbuf_i64(jb, r0);
    JBUF_LIT(jb, ",\"r1\":");
    jbuf_i64(jb, r1);
    JBUF_LIT(jb, ",\"c0\":");
    jbuf_i64(jb, c0);
    JBUF_LIT(jb, ",\"c1\":");
    jbuf_i64(jb, c1);
    jbuf_char(jb, '}');
}

static void emit_prep_scout_unit_ex(ShJsonBuf *jb, const ShLiveMatch *lm, int32_t seat,
                                    const ShMatchUnit *u, int32_t x, int32_t y,
                                    const char *area, bool include_dir, int32_t dir_override);

static void lm_emit_leader_top_json(ShJsonBuf *jb, const ShLiveMatch *lm) {
    typedef struct LeaderRow {
        int32_t seat;
        uint32_t uid;
        char chess_id[48];
        int32_t tier;
        double dmg;
    } LeaderRow;
    LeaderRow rows[128];
    int32_t n = 0;

    for (int32_t s = 0; s < lm->match.num_players; s++) {
        const ShBattle *b = lm->battles[s];
        if (!b) continue;
        for (int32_t i = 0; i < b->unit_count; i++) {
            const ShUnit *u = &b->units[i];
            if (u->side != SH_SIDE_ALLY || !(u->stat_boss_dmg > 1e-6)) continue;
            /* Attribute summons back to their root operator if owner_slot is set */
            const ShUnit *root = u;
            if (u->owner_slot >= 0 && u->owner_slot < b->unit_count) {
                root = &b->units[u->owner_slot];
            }
            int32_t useat = lm_resolve_unit_owner_seat(lm, b, s, root);
            uint32_t ruid = root->match_uid > 0u ? root->match_uid : (uint32_t)root->id;
            int32_t found = -1;
            for (int32_t r = 0; r < n; r++) {
                if (rows[r].seat == useat && rows[r].uid == ruid) { found = r; break; }
            }
            if (found >= 0) {
                rows[found].dmg += u->stat_boss_dmg;
            } else if (n < 128) {
                LeaderRow *lr = &rows[n++];
                memset(lr, 0, sizeof(*lr));
                lr->seat = useat;
                lr->uid = ruid;
                lr->dmg = u->stat_boss_dmg;
                lr->tier = 1;
                const char *cid_s = NULL;
                const ShUnitDefEntry *udef = (lm->gd && root->def_id >= 0) ? sh_gd_get_unit(lm->gd, root->def_id) : NULL;
                if (udef && udef->id_str[0]) {
                    cid_s = udef->id_str;
                }
                if (cid_s) {
                    copy_str_bounded(lr->chess_id, sizeof(lr->chess_id), cid_s);
                    if (lm->data_store) {
                        int32_t dci = sh_data_find_chess(lm->data_store, cid_s);
                        if (dci >= 0 && lm->data_store->chess[dci].tier > 0) {
                            lr->tier = lm->data_store->chess[dci].tier;
                        }
                    }
                } else {
                    snprintf(lr->chess_id, sizeof(lr->chess_id), "unit_%d", root->def_id);
                }
                if (lr->tier < 0) lr->tier = 0;
                if (lr->tier > 10) lr->tier = 10;
            }
        }
    }

    /* Sort by dmg desc, seat asc, uid asc */
    for (int32_t i = 0; i < n; i++) {
        int32_t best = i;
        for (int32_t j = i + 1; j < n; j++) {
            bool better = false;
            if (rows[j].dmg > rows[best].dmg + 1e-9) better = true;
            else if (fabs(rows[j].dmg - rows[best].dmg) <= 1e-9) {
                if (rows[j].seat < rows[best].seat) better = true;
                else if (rows[j].seat == rows[best].seat && rows[j].uid < rows[best].uid) better = true;
            }
            if (better) best = j;
        }
        if (best != i) {
            LeaderRow tmp = rows[i]; rows[i] = rows[best]; rows[best] = tmp;
        }
    }

    JBUF_LIT(jb, ",\"leaderTop\":[");
    int32_t lim = n < 3 ? n : 3;
    for (int32_t i = 0; i < lim; i++) {
        if (i > 0) jbuf_char(jb, ',');
        int64_t dv = lm_round_i64(rows[i].dmg);
        if (dv < 1) dv = 1;
        JBUF_LIT(jb, "{\"pid\":");
        jbuf_str(jb, seat_valid(lm, rows[i].seat) ? lm->player_ids[rows[i].seat] : "");
        JBUF_LIT(jb, ",\"uid\":");
        jbuf_u64(jb, rows[i].uid);
        JBUF_LIT(jb, ",\"chess\":");
        jbuf_str(jb, rows[i].chess_id);
        JBUF_LIT(jb, ",\"tier\":");
        jbuf_i64(jb, rows[i].tier);
        JBUF_LIT(jb, ",\"dmg\":");
        jbuf_i64(jb, dv);
        jbuf_char(jb, '}');
    }
    jbuf_char(jb, ']');
}

size_t sh_live_match_emit_public_json(const ShLiveMatch *lm, int64_t now_ms,
                                      char *buf, size_t cap) {
    if (!lm) return 0u;
    ShJsonBuf jb;
    jbuf_init(&jb, buf, cap);

    char mid_str[32];
    format_match_id_str(mid_str, lm->match.match_id);
    bool is_boss_round = (lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active;

    JBUF_LIT(&jb, "{\"t\":\"m.public\",\"matchId\":");
    jbuf_str(&jb, mid_str);
    JBUF_LIT(&jb, ",\"seq\":");
    jbuf_u64(&jb, lm->seq);
    JBUF_LIT(&jb, ",\"phase\":");
    jbuf_str(&jb, sh_phase_name(lm->phase));
    JBUF_LIT(&jb, ",\"round\":");
    jbuf_i64(&jb, lm->round);
    JBUF_LIT(&jb, ",\"lastRound\":");
    jbuf_i64(&jb, lm->max_rounds);
    JBUF_LIT(&jb, ",\"maxRounds\":");
    jbuf_i64(&jb, lm->max_rounds);
    JBUF_LIT(&jb, ",\"deadline\":");
    jbuf_i64(&jb, lm->phase_deadline_ms);
    JBUF_LIT(&jb, ",\"phaseDeadline\":");
    jbuf_i64(&jb, lm->phase_deadline_ms);
    JBUF_LIT(&jb, ",\"serverNow\":");
    jbuf_i64(&jb, now_ms);
    JBUF_LIT(&jb, ",\"modeId\":");
    jbuf_str(&jb, lm->mode_id);
    JBUF_LIT(&jb, ",\"difficulty\":");
    jbuf_str(&jb, lm->difficulty);
    if (lm->version_str[0] != '\0' && strcmp(lm->version_str, "act2autochess") != 0) {
        JBUF_LIT(&jb, ",\"version\":");
        jbuf_str(&jb, lm->version_str);
    }
    if (lm->cs_str[0] != '\0') {
        JBUF_LIT(&jb, ",\"cs\":");
        jbuf_str(&jb, lm->cs_str);
    }
    JBUF_LIT(&jb, ",\"experimental\":");
    {
        char exp_buf[512];
        uint8_t rmode = (lm->match.num_players > 1 || lm->cfg.room_capacity > 1u) ? SH_ROOM_COOP : SH_ROOM_SOLO;
        uint8_t rcap = lm->cfg.room_capacity ? lm->cfg.room_capacity : (uint8_t)lm->match.num_players;
        size_t elen = sh_lobby_format_experimental_json(
            lm->cfg.exp_flags, rmode, rcap,
            lm->cfg.enemy_hp_mul_x100, lm->cfg.enemy_atk_mul_x100,
            lm->cfg.enemy_hp_plan, lm->cfg.enemy_hp_plan_len,
            exp_buf, sizeof(exp_buf));
        if (elen > 0u) jbuf_raw(&jb, exp_buf, elen);
        else JBUF_LIT(&jb, "{}");
    }
    JBUF_LIT(&jb, ",\"stageId\":");
    jbuf_str(&jb, lm->stage_id);
    JBUF_LIT(&jb, ",\"setupRevision\":");
    jbuf_i64(&jb, lm->setup_revision);
    JBUF_LIT(&jb, ",\"rerollVote\":");
    if (lm->reroll_vote_active && lm->phase == SH_PHASE_INFO_CHECK) {
        JBUF_LIT(&jb, "{\"id\":");
        jbuf_u64(&jb, lm->reroll_vote_id);
        JBUF_LIT(&jb, ",\"proposerId\":");
        jbuf_str(&jb, lm->player_ids[lm->reroll_vote_proposer]);
        JBUF_LIT(&jb, ",\"voters\":[");
        bool fv = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->reroll_vote_voters_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fv) jbuf_char(&jb, ',');
            fv = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "],\"agreed\":[");
        fv = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->reroll_vote_agreed_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fv) jbuf_char(&jb, ',');
            fv = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "],\"rejected\":[");
        fv = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->reroll_vote_rejected_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fv) jbuf_char(&jb, ',');
            fv = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "],\"need\":");
        jbuf_i64(&jb, lm->reroll_vote_need);
        JBUF_LIT(&jb, ",\"deadline\":");
        jbuf_i64(&jb, lm->reroll_vote_deadline_ms);
        jbuf_char(&jb, '}');
    } else {
        JBUF_LIT(&jb, "null");
    }
    JBUF_LIT(&jb, ",\"kickVote\":");
    if (lm->kick_vote_active && lm->phase != SH_PHASE_RESULT && lm->phase != SH_PHASE_ENDED) {
        JBUF_LIT(&jb, "{\"id\":");
        jbuf_u64(&jb, lm->kick_vote_id);
        JBUF_LIT(&jb, ",\"proposerId\":");
        jbuf_str(&jb, lm->player_ids[lm->kick_vote_proposer]);
        JBUF_LIT(&jb, ",\"targetId\":");
        jbuf_str(&jb, lm->player_ids[lm->kick_vote_target]);
        JBUF_LIT(&jb, ",\"voters\":[");
        bool fv = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->kick_vote_voters_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fv) jbuf_char(&jb, ',');
            fv = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "],\"agreed\":[");
        fv = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->kick_vote_agreed_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fv) jbuf_char(&jb, ',');
            fv = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "],\"rejected\":[");
        fv = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->kick_vote_rejected_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fv) jbuf_char(&jb, ',');
            fv = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "],\"need\":");
        jbuf_i64(&jb, lm->kick_vote_need);
        JBUF_LIT(&jb, ",\"deadline\":");
        jbuf_i64(&jb, lm->kick_vote_deadline_ms);
        jbuf_char(&jb, '}');
    } else {
        JBUF_LIT(&jb, "null");
    }

    /* speedVote: { agreed: string[], voters: int, ids: string[], need: int, next: bool, on: bool, speed: int } */
    int32_t voter_seats[SH_MAX_PLAYER_CAPACITY];
    int32_t voters = 0, agreed_cnt = 0, need = 1;
    live_speed_vote_tally(lm, voter_seats, &voters, &agreed_cnt, &need);
    bool speed_on = (lm->combat_speed > 1);
    bool speed_next = (voters > 0 && agreed_cnt >= need);

    JBUF_LIT(&jb, ",\"speedVote\":{\"agreed\":[");
    bool first_ag = true;
    for (int32_t i = 0; i < voters; i++) {
        int32_t s = voter_seats[i];
        if (!lm->seats[s].speed_vote) continue;
        if (!first_ag) jbuf_char(&jb, ',');
        first_ag = false;
        jbuf_str(&jb, lm->player_ids[s]);
    }
    JBUF_LIT(&jb, "],\"voters\":");
    jbuf_i64(&jb, voters);
    JBUF_LIT(&jb, ",\"ids\":[");
    for (int32_t i = 0; i < voters; i++) {
        if (i > 0) jbuf_char(&jb, ',');
        jbuf_str(&jb, lm->player_ids[voter_seats[i]]);
    }
    JBUF_LIT(&jb, "],\"need\":");
    jbuf_i64(&jb, need);
    JBUF_LIT(&jb, ",\"next\":");
    jbuf_bool(&jb, speed_next);
    JBUF_LIT(&jb, ",\"on\":");
    jbuf_bool(&jb, speed_on);
    JBUF_LIT(&jb, ",\"speed\":");
    jbuf_i64(&jb, lm->data_store ? ((int64_t)lm->combat_speed * 2) : (int64_t)lm->combat_speed);
    jbuf_char(&jb, '}');

    if (lm->regulation_bond_draw) {
        JBUF_LIT(&jb, ",\"bondDraw\":\"regulation\"");
    }
    if (lm->has_bond_choice && lm->bond_choice_group_len > 0) {
        JBUF_LIT(&jb, ",\"bondChoice\":{\"groups\":[[");
        for (int32_t k = 0; k < lm->bond_choice_group_len && k < SH_MATCH_MAX_BONDS; k++) {
            if (k > 0) jbuf_char(&jb, ',');
            char btmp[32];
            jbuf_str(&jb, resolve_bond_id_str(lm, lm->bond_choice_groups[0][k], btmp));
        }
        JBUF_LIT(&jb, "],[");
        for (int32_t k = 0; k < lm->bond_choice_group_len && k < SH_MATCH_MAX_BONDS; k++) {
            if (k > 0) jbuf_char(&jb, ',');
            char btmp[32];
            jbuf_str(&jb, resolve_bond_id_str(lm, lm->bond_choice_groups[1][k], btmp));
        }
        JBUF_LIT(&jb, "]],\"picked\":");
        jbuf_i64(&jb, lm->bond_choice_picked);
        jbuf_char(&jb, '}');
    }

    /* factions, disabledBonds, drawnDisabledBonds, bannedChess */
    JBUF_LIT(&jb, ",\"factions\":[");
    for (int32_t fi = 0; fi < lm->faction_count && fi < 4; fi++) {
        if (fi > 0) jbuf_char(&jb, ',');
        jbuf_str(&jb, lm->factions[fi]);
    }
    JBUF_LIT(&jb, "],\"disabledBonds\":[");
    int32_t nb = lm->match.catalog ? lm->match.catalog->num_bonds : 0;
    if (nb > SH_MATCH_MAX_BONDS) nb = SH_MATCH_MAX_BONDS;
    uint32_t all_disabled_mask = lm->match.disabled_bond_mask | lm->drawn_disabled_bond_mask | lm->static_disabled_bond_mask;
    uint32_t drawn_mask = (lm->drawn_disabled_bond_mask != 0u || lm->static_disabled_bond_mask != 0u)
                              ? lm->drawn_disabled_bond_mask
                              : lm->match.disabled_bond_mask;
    bool first_db = true;
    for (int32_t b = 0; b < nb; b++) {
        if ((all_disabled_mask & (UINT32_C(1) << (uint32_t)b)) == 0u) continue;
        if (!first_db) jbuf_char(&jb, ',');
        first_db = false;
        char btmp[32];
        jbuf_str(&jb, resolve_bond_id_str(lm, b, btmp));
    }
    JBUF_LIT(&jb, "],\"drawnDisabledBonds\":[");
    first_db = true;
    for (int32_t b = 0; b < nb; b++) {
        if ((drawn_mask & (UINT32_C(1) << (uint32_t)b)) == 0u) continue;
        if (!first_db) jbuf_char(&jb, ',');
        first_db = false;
        char btmp[32];
        jbuf_str(&jb, resolve_bond_id_str(lm, b, btmp));
    }
    JBUF_LIT(&jb, "],\"bannedChess\":[");
    bool first_bc = true;
    for (int32_t c = 0; c < lm->match.pool.num_chess; c++) {
        if (lm->match.pool.entries[c].active) continue;
        if (!first_bc) jbuf_char(&jb, ',');
        first_bc = false;
        char ctmp[32];
        jbuf_str(&jb, resolve_chess_id_str(lm, c, ctmp));
    }
    JBUF_LIT(&jb, "],\"bossId\":");
    jbuf_str(&jb, lm->boss_id);
    JBUF_LIT(&jb, ",\"hiddenBossId\":");
    if (lm->hidden_boss_id[0] != '\0') jbuf_str(&jb, lm->hidden_boss_id);
    else JBUF_LIT(&jb, "null");
    JBUF_LIT(&jb, ",\"bossRound\":");
    jbuf_i64(&jb, lm->boss_round);
    JBUF_LIT(&jb, ",\"hiddenRound\":");
    if (lm->hidden_round > 0) jbuf_i64(&jb, lm->hidden_round);
    else JBUF_LIT(&jb, "null");
    JBUF_LIT(&jb, ",\"bossPairs\":");
    if (lm->boss_pair_count > 0 && is_boss_round) {
        jbuf_char(&jb, '[');
        for (int32_t pi = 0; pi < lm->boss_pair_count; pi++) {
            if (pi > 0) jbuf_char(&jb, ',');
            jbuf_char(&jb, '[');
            jbuf_str(&jb, lm->player_ids[lm->boss_pairs[pi][0]]);
            if (lm->boss_pairs[pi][1] >= 0) {
                jbuf_char(&jb, ',');
                jbuf_str(&jb, lm->player_ids[lm->boss_pairs[pi][1]]);
            }
            jbuf_char(&jb, ']');
        }
        jbuf_char(&jb, ']');
    } else {
        JBUF_LIT(&jb, "null");
    }
    JBUF_LIT(&jb, ",\"spRound\":");
    jbuf_bool(&jb, lm->phase == SH_PHASE_SP_DRAFT ||
                   (lm->round > 0 && (lm->round == 3 || lm->round == 6 || lm->round == 9)));
    JBUF_LIT(&jb, ",\"combatMode\":\"server\",\"localReplica\":false,\"paused\":");
    jbuf_bool(&jb, lm->paused);
    if (lm->paused && lm->paused_at_ms > 0) {
        JBUF_LIT(&jb, ",\"pausedAt\":");
        jbuf_i64(&jb, lm->paused_at_ms);
    }
    if (lm->offline_hold) {
        JBUF_LIT(&jb, ",\"offlineHold\":true");
    }
    int32_t pcap = lm->cfg.room_capacity > 0
                       ? (int32_t)lm->cfg.room_capacity
                       : (lm->match.num_players > 4 ? lm->match.num_players : 4);
    JBUF_LIT(&jb, ",\"playerCapacity\":");
    jbuf_i64(&jb, pcap);
    JBUF_LIT(&jb, ",\"poolGroups\":[");
    {
        int32_t ng = (lm->match.num_players + 3) / 4;
        if (ng < 1) ng = 1;
        for (int32_t g = 0; g < ng; g++) {
            if (g > 0) jbuf_char(&jb, ',');
            int32_t s0 = g * 4;
            int32_t s1 = s0 + 4;
            if (s1 > lm->match.num_players) s1 = lm->match.num_players;
            int32_t gcnt = s1 - s0;
            JBUF_LIT(&jb, "{\"id\":");
            jbuf_i64(&jb, g);
            JBUF_LIT(&jb, ",\"scale\":");
            jbuf_i64(&jb, gcnt > 1 ? 2 : 1);
            JBUF_LIT(&jb, ",\"playerIds\":[");
            for (int32_t gs = s0; gs < s1; gs++) {
                if (gs > s0) jbuf_char(&jb, ',');
                jbuf_str(&jb, lm->player_ids[gs]);
            }
            JBUF_LIT(&jb, "]}");
        }
    }
    jbuf_char(&jb, ']');
    JBUF_LIT(&jb, ",\"combatSpeed\":");
    jbuf_i64(&jb, lm->combat_speed);
    JBUF_LIT(&jb, ",\"teamLp\":");
    jbuf_i64(&jb, lm->team_lp);
    JBUF_LIT(&jb, ",\"teamMaxLp\":");
    jbuf_i64(&jb, lm->team_max_lp);
    JBUF_LIT(&jb, ",\"sharedBossHp\":");
    jbuf_i64(&jb, lm_round_i64(lm->shared_boss_hp));
    JBUF_LIT(&jb, ",\"sharedBossMaxHp\":");
    jbuf_i64(&jb, lm_round_i64(lm->shared_boss_max_hp));
    JBUF_LIT(&jb, ",\"victory\":");
    jbuf_bool(&jb, lm->victory);

    /* revival object (official cost=10, minDonorLp=11, 15s SETTLE window) */
    bool rev_en = lm_revival_enabled(lm);
    bool rev_open = rev_en && lm->revival_window_open && lm->phase == SH_PHASE_SETTLE &&
                    lm->revival_deadline_ms > now_ms;
    JBUF_LIT(&jb, ",\"revival\":{\"enabled\":");
    jbuf_bool(&jb, rev_en);
    JBUF_LIT(&jb, ",\"cost\":10,\"minDonorLp\":11,\"windowOpen\":");
    jbuf_bool(&jb, rev_open);
    JBUF_LIT(&jb, ",\"deadline\":");
    jbuf_i64(&jb, rev_open ? lm->revival_deadline_ms : 0);
    JBUF_LIT(&jb, ",\"matchId\":");
    jbuf_str(&jb, mid_str);
    JBUF_LIT(&jb, ",\"round\":");
    jbuf_i64(&jb, lm->round);
    JBUF_LIT(&jb, ",\"eligible\":[");
    if (rev_open) {
        bool fe = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (lm->match.players[s].is_bot) continue;
            if (!lm_revival_donor_eligible(lm, s)) continue;
            if (!fe) jbuf_char(&jb, ',');
            fe = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
    }
    JBUF_LIT(&jb, "]}");

    if (lm->is_test) {
        JBUF_LIT(&jb, ",\"test\":true,\"testActions\":");
        jbuf_u64(&jb, lm->test_actions);
        JBUF_LIT(&jb, ",\"testTimers\":");
        jbuf_bool(&jb, !lm->timers_paused);
        JBUF_LIT(&jb, ",\"testLog\":[");
        for (uint8_t ti = 0u; ti < lm->test_log_count && ti < SH_TEST_PUBLIC_LOG_CAP; ti++) {
            const ShTestLogEntry *te = &lm->test_log[ti];
            if (ti > 0u) jbuf_char(&jb, ',');
            JBUF_LIT(&jb, "{\"seq\":");
            jbuf_u64(&jb, te->seq);
            JBUF_LIT(&jb, ",\"playerId\":");
            jbuf_str(&jb, te->player_id);
            JBUF_LIT(&jb, ",\"cmd\":");
            jbuf_str(&jb, te->cmd);
            JBUF_LIT(&jb, ",\"args\":");
            if (te->args_json[0] == '{') jbuf_raw(&jb, te->args_json, strlen(te->args_json));
            else JBUF_LIT(&jb, "{}");
            JBUF_LIT(&jb, ",\"at\":");
            jbuf_i64(&jb, te->at_ms);
            JBUF_LIT(&jb, ",\"ok\":");
            jbuf_bool(&jb, te->ok);
            if (te->code[0]) {
                JBUF_LIT(&jb, ",\"code\":");
                jbuf_str(&jb, te->code);
            }
            jbuf_char(&jb, '}');
        }
        jbuf_char(&jb, ']');
    }

    /* players[] */
    JBUF_LIT(&jb, ",\"players\":[");
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (s > 0) jbuf_char(&jb, ',');
        const ShMatchPlayer *p = &lm->match.players[s];
        const ShLiveSeat *ls = &lm->seats[s];
        bool alive = (!p->eliminated && !ls->left);
        char fid[64];
        format_seat_field_id(fid, lm, s);
        char bnd_tmp[32];
        const char *band_str = resolve_band_id_str(lm, s, bnd_tmp);

        JBUF_LIT(&jb, "{\"playerId\":");
        jbuf_str(&jb, lm->player_ids[s]);
        JBUF_LIT(&jb, ",\"id\":");
        jbuf_u64(&jb, p->player_id);
        JBUF_LIT(&jb, ",\"seat\":");
        jbuf_i64(&jb, s);
        JBUF_LIT(&jb, ",\"name\":");
        jbuf_str(&jb, lm->player_names[s]);
        JBUF_LIT(&jb, ",\"isBot\":");
        jbuf_bool(&jb, p->is_bot != 0);
        JBUF_LIT(&jb, ",\"connected\":");
        jbuf_bool(&jb, p->is_bot != 0 || (ls->connected && !ls->left));
        JBUF_LIT(&jb, ",\"alive\":");
        jbuf_bool(&jb, alive);
        JBUF_LIT(&jb, ",\"left\":");
        jbuf_bool(&jb, ls->left);
        JBUF_LIT(&jb, ",\"eliminated\":");
        jbuf_bool(&jb, !alive);
        JBUF_LIT(&jb, ",\"revived\":");
        jbuf_bool(&jb, ls->revived);
        JBUF_LIT(&jb, ",\"pendingDeath\":");
        jbuf_bool(&jb, ls->pending_death);
        JBUF_LIT(&jb, ",\"revivalUnavailableReason\":");
        if (ls->revival_unavail_reason[0] != '\0') jbuf_str(&jb, ls->revival_unavail_reason);
        else JBUF_LIT(&jb, "null");
        JBUF_LIT(&jb, ",\"lp\":");
        jbuf_i64(&jb, p->hp > 0 ? p->hp : 0);
        JBUF_LIT(&jb, ",\"hp\":");
        jbuf_i64(&jb, p->hp);
        JBUF_LIT(&jb, ",\"bandId\":");
        if (band_str) jbuf_str(&jb, band_str);
        else JBUF_LIT(&jb, "null");
        JBUF_LIT(&jb, ",\"band\":");
        jbuf_i64(&jb, ls->band_id);
        JBUF_LIT(&jb, ",\"sp\":");
        jbuf_i64(&jb, ls->sp_id);
        JBUF_LIT(&jb, ",\"bondPlan\":");
        if (lm->seat_bond_plan[s][0] != '\0') jbuf_str(&jb, lm->seat_bond_plan[s]);
        else JBUF_LIT(&jb, "null");
        JBUF_LIT(&jb, ",\"bondPlanSub\":[");
        for (int32_t sb = 0; sb < lm->seat_bond_plan_sub_cnt[s] && sb < 4; sb++) {
            if (sb > 0) jbuf_char(&jb, ',');
            jbuf_str(&jb, lm->seat_bond_plan_sub[s][sb]);
        }
        jbuf_char(&jb, ']');
        JBUF_LIT(&jb, ",\"shopLevel\":");
        jbuf_i64(&jb, p->level);
        JBUF_LIT(&jb, ",\"level\":");
        jbuf_i64(&jb, p->level);
        JBUF_LIT(&jb, ",\"gold\":");
        jbuf_i64(&jb, p->gold);
        JBUF_LIT(&jb, ",\"boardCount\":");
        jbuf_i64(&jb, count_board_units_p(p));
        JBUF_LIT(&jb, ",\"ready\":");
        jbuf_bool(&jb, lm->phase == SH_PHASE_CUSTOM_CHECK ? ls->diy_bring_confirmed : (p->ready != 0));
        JBUF_LIT(&jb, ",\"bonds\":");
        if (alive || ls->pending_death) emit_bond_array(&jb, lm, p, false, false);
        else JBUF_LIT(&jb, "[]");
        JBUF_LIT(&jb, ",\"fieldId\":");
        if (sh_phase_is_combat(lm->phase) && lm_battle_of_seat(lm, s) != NULL) {
            jbuf_str(&jb, fid);
        } else {
            JBUF_LIT(&jb, "null");
        }
        JBUF_LIT(&jb, ",\"status\":");
        jbuf_str(&jb, seat_status_str(lm, s));
        JBUF_LIT(&jb, ",\"autoplay\":");
        jbuf_bool(&jb, ls->autoplay);
        if (ls->offline_takeover && ls->autoplay && !ls->connected) {
            JBUF_LIT(&jb, ",\"offlineTakeover\":true");
        }
        if (ls->pending_lp_loss > 0 &&
            (lm->phase == SH_PHASE_COMBAT || lm->phase == SH_PHASE_UNITE)) {
            JBUF_LIT(&jb, ",\"pendingLp\":");
            jbuf_i64(&jb, ls->pending_lp_loss);
        }
        if (lm->phase == SH_PHASE_UNITE &&
            (lm->unite_leaker_mask & (UINT32_C(1) << (uint32_t)s)) != 0u) {
            JBUF_LIT(&jb, ",\"uniteLeft\":");
            jbuf_i64(&jb, ls->unite_left > 0 ? ls->unite_left : 0);
        }
        JBUF_LIT(&jb, ",\"winStreak\":");
        jbuf_i64(&jb, p->win_streak);
        if (p->win_streak >= 3) {
            JBUF_LIT(&jb, ",\"winStreakLevel\":");
            jbuf_i64(&jb, p->win_streak >= 5 ? 2 : 1);
        }
        JBUF_LIT(&jb, ",\"loseStreak\":");
        jbuf_i64(&jb, p->lose_streak);
        JBUF_LIT(&jb, ",\"kills\":");
        jbuf_i64(&jb, ls->total_kills);
        JBUF_LIT(&jb, ",\"leaks\":");
        jbuf_i64(&jb, ls->total_leaks);
        JBUF_LIT(&jb, ",\"bossDmg\":");
        jbuf_i64(&jb, lm_round_i64(ls->total_boss_dmg));
        if (lm->shared_boss_max_hp > 0.0 && ls->total_boss_dmg > 0.0) {
            double br = ls->total_boss_dmg / lm->shared_boss_max_hp;
            int32_t bdl = br >= 0.80 ? 3 : (br >= 0.50 ? 2 : (br >= 0.20 ? 1 : 0));
            if (bdl > 0) {
                JBUF_LIT(&jb, ",\"bossDamageLevel\":");
                jbuf_i64(&jb, bdl);
            }
        }
        if (ls->ai_takeover_round > 0) {
            JBUF_LIT(&jb, ",\"aiTakeoverRound\":");
            jbuf_i64(&jb, ls->ai_takeover_round);
        }
        JBUF_LIT(&jb, ",\"skins\":");
        if (lm->seat_skins_json[s] && lm->seat_skins_json[s][0] == '{') {
            jbuf_raw(&jb, lm->seat_skins_json[s], strlen(lm->seat_skins_json[s]));
        } else {
            JBUF_LIT(&jb, "{}");
        }
        jbuf_char(&jb, '}');
    }
    jbuf_char(&jb, ']');

    /* fields[] — empty outside combat phases */
    JBUF_LIT(&jb, ",\"fields\":[");
    if (lm->phase == SH_PHASE_UNITE && lm->unite_battle) {
        const ShBattle *ub = lm->unite_battle;
        JBUF_LIT(&jb, "{\"fieldId\":\"u\",\"kind\":\"unite\",\"players\":[");
        bool fp = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->unite_helper_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fp) jbuf_char(&jb, ',');
            fp = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "],\"live\":");
        jbuf_bool(&jb, !ub->finished);
        JBUF_LIT(&jb, ",\"progress\":{\"gt\":");
        jbuf_f3(&jb, ub->time);
        JBUF_LIT(&jb, ",\"killed\":");
        jbuf_i64(&jb, ub->killed);
        JBUF_LIT(&jb, ",\"total\":");
        jbuf_i64(&jb, ub->total);
        JBUF_LIT(&jb, ",\"resolved\":");
        jbuf_i64(&jb, ub->killed + ub->leaked_count);
        JBUF_LIT(&jb, ",\"leaks\":");
        jbuf_i64(&jb, ub->leaked_count);
        JBUF_LIT(&jb, ",\"done\":");
        jbuf_bool(&jb, ub->finished);
        JBUF_LIT(&jb, "}}");
    } else if (sh_phase_is_combat(lm->phase)) {
        bool first_f = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            const ShBattle *b = lm->battles[s];
            if (!b) continue;
            if (!first_f) jbuf_char(&jb, ',');
            first_f = false;
            char fid[64];
            format_seat_field_id(fid, lm, s);
            bool live = !b->finished;
            const char *fkind = (b->cfg.kind == SH_BATTLE_HIDDEN) ? "hidden"
                              : (b->cfg.kind == SH_BATTLE_BOSS)   ? "boss"
                              : (b->cfg.kind == SH_BATTLE_UNITE)  ? "unite"
                                                                  : "normal";
            double gt = b->time;
            int32_t killed = b->killed;
            int32_t total = b->total;
            int32_t leaks = b->leaked_count;
            int32_t resolved = killed + leaks;
            bool done = b->finished;
            int32_t partner = lm->seat_boss_partner[s];

            JBUF_LIT(&jb, "{\"fieldId\":");
            jbuf_str(&jb, fid);
            JBUF_LIT(&jb, ",\"kind\":");
            jbuf_str(&jb, fkind);
            JBUF_LIT(&jb, ",\"players\":[");
            jbuf_str(&jb, lm->player_ids[s]);
            if (partner >= 0 && seat_valid(lm, partner) && lm->battles[partner] == NULL) {
                jbuf_char(&jb, ',');
                jbuf_str(&jb, lm->player_ids[partner]);
            }
            JBUF_LIT(&jb, "],\"live\":");
            jbuf_bool(&jb, live);
            JBUF_LIT(&jb, ",\"progress\":{\"gt\":");
            jbuf_f3(&jb, gt);
            JBUF_LIT(&jb, ",\"killed\":");
            jbuf_i64(&jb, killed);
            JBUF_LIT(&jb, ",\"total\":");
            jbuf_i64(&jb, total);
            JBUF_LIT(&jb, ",\"resolved\":");
            jbuf_i64(&jb, resolved);
            JBUF_LIT(&jb, ",\"leaks\":");
            jbuf_i64(&jb, leaks);
            JBUF_LIT(&jb, ",\"done\":");
            jbuf_bool(&jb, done);
            JBUF_LIT(&jb, "}}");
        }
    }
    jbuf_char(&jb, ']');

    if ((lm->phase == SH_PHASE_FINAL_ASSAULT || lm->phase == SH_PHASE_HIDDEN_CORE) &&
        lm->boss_overtime_at_ms > 0) {
        JBUF_LIT(&jb, ",\"overtimeAt\":");
        jbuf_i64(&jb, lm->boss_overtime_at_ms);
    }

    if (lm->phase == SH_PHASE_UNITE && lm->unite_active) {
        JBUF_LIT(&jb, ",\"unite\":{\"helpers\":[");
        bool fp = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->unite_helper_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fp) jbuf_char(&jb, ',');
            fp = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "],\"leakers\":[");
        fp = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->unite_leaker_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fp) jbuf_char(&jb, ',');
            fp = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "]}");
    }

    if (lm->phase == SH_PHASE_SETTLE && lm->has_unite_result) {
        JBUF_LIT(&jb, ",\"uniteResult\":{\"through\":");
        jbuf_i64(&jb, lm->unite_result_through);
        JBUF_LIT(&jb, ",\"helpers\":[");
        bool fp = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->unite_result_helper_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fp) jbuf_char(&jb, ',');
            fp = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "],\"leakers\":[");
        fp = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->unite_result_leaker_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fp) jbuf_char(&jb, ',');
            fp = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "],\"losses\":{");
        fp = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (!seat_alive(lm, s) && (lm->unite_result_leaker_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fp) jbuf_char(&jb, ',');
            fp = false;
            jbuf_str(&jb, lm->player_ids[s]);
            jbuf_char(&jb, ':');
            jbuf_i64(&jb, lm->unite_result_losses[s]);
        }
        JBUF_LIT(&jb, "}}");
    }

    /* Conditional bossHp & leaderTop on boss round */
    if (is_boss_round) {
        JBUF_LIT(&jb, ",\"bossHp\":{\"hp\":");
        jbuf_i64(&jb, lm_round_i64(lm->shared_boss_hp > 0.0 ? lm->shared_boss_hp : 0.0));
        JBUF_LIT(&jb, ",\"max\":");
        jbuf_i64(&jb, lm_round_i64(lm->shared_boss_max_hp));
        jbuf_char(&jb, '}');
        if (lm->phase == SH_PHASE_FINAL_ASSAULT || lm->phase == SH_PHASE_HIDDEN_CORE ||
            lm->phase == SH_PHASE_COMBAT || lm->phase == SH_PHASE_SETTLE) {
            lm_emit_leader_top_json(&jb, lm);
        }
    }

    /* Conditional diyCheck object during CUSTOM_CHECK */
    if (lm->phase == SH_PHASE_CUSTOM_CHECK && lm->cfg.has_diy_bring) {
        JBUF_LIT(&jb, ",\"diyCheck\":{\"limits\":{\"5\":2,\"6\":2},\"picks\":{");
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (s > 0) jbuf_char(&jb, ',');
            jbuf_str(&jb, lm->player_ids[s]);
            jbuf_char(&jb, ':');
            if (lm->seats[s].diy_bring_confirmed) {
                const char *dbj = lm->seats[s].diy_bring_json[0] ? lm->seats[s].diy_bring_json : "[]";
                jbuf_raw(&jb, dbj, strlen(dbj));
            } else {
                JBUF_LIT(&jb, "null");
            }
        }
        JBUF_LIT(&jb, "},\"untimed\":");
        jbuf_bool(&jb, live_is_solo_untimed(lm));
        jbuf_char(&jb, '}');
    }

    /* Conditional draft object during BAND_DRAFT */
    if (lm->phase == SH_PHASE_BAND_DRAFT) {
        bool is_untimed = live_is_solo_untimed(lm);
        bool is_free = live_is_free_draft(lm);
        bool is_concurrent = is_free || (lm->match.num_players > 4);
        int32_t turn_seat = is_concurrent ? -1 : lm_draft_current_turn(lm);
        JBUF_LIT(&jb, ",\"draft\":{\"order\":[");
        bool first_o = true;
        if (lm->draft_order_count > 0) {
            for (int32_t i = 0; i < lm->draft_order_count; i++) {
                int32_t s = lm->draft_order[i];
                if (!seat_valid(lm, s) || !seat_alive(lm, s)) continue;
                if (!first_o) jbuf_char(&jb, ',');
                first_o = false;
                jbuf_str(&jb, lm->player_ids[s]);
            }
        } else {
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if (!seat_alive(lm, s)) continue;
                if (!first_o) jbuf_char(&jb, ',');
                first_o = false;
                jbuf_str(&jb, lm->player_ids[s]);
            }
        }
        JBUF_LIT(&jb, "],\"turn\":");
        if (turn_seat >= 0) jbuf_str(&jb, lm->player_ids[turn_seat]);
        else JBUF_LIT(&jb, "null");
        JBUF_LIT(&jb, ",\"picks\":{");
        bool first_pk = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            char bnd_tmp[32];
            const char *bstr = resolve_band_id_str(lm, s, bnd_tmp);
            if (!bstr) continue;
            if (!first_pk) jbuf_char(&jb, ',');
            first_pk = false;
            jbuf_str(&jb, lm->player_ids[s]);
            jbuf_char(&jb, ':');
            jbuf_str(&jb, bstr);
        }
        JBUF_LIT(&jb, "},\"skipsLeft\":{");
        bool first_sk = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (!seat_alive(lm, s)) continue;
            if (!first_sk) jbuf_char(&jb, ',');
            first_sk = false;
            jbuf_str(&jb, lm->player_ids[s]);
            jbuf_char(&jb, ':');
            jbuf_i64(&jb, lm->draft_skips_left[s] > 0 ? lm->draft_skips_left[s] : 0);
        }
        JBUF_LIT(&jb, "},\"turnDeadline\":");
        jbuf_i64(&jb, is_untimed ? 0 : lm->phase_deadline_ms);
        JBUF_LIT(&jb, ",\"turnSeconds\":");
        jbuf_f3(&jb, is_untimed ? 0.0 : ((double)lm->cfg.band_draft_ms / 1000.0));
        JBUF_LIT(&jb, ",\"untimed\":");
        jbuf_bool(&jb, is_untimed);
        if (is_concurrent) {
            JBUF_LIT(&jb, ",\"concurrent\":true");
        }
        if (lm->match.num_players <= 4) {
            bool any_res = false;
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if (lm->match.players[s].is_bot && seat_alive(lm, s) &&
                    lm->seats[s].band_id < 0 && lm->seat_bot_bands[s][0] != '\0') {
                    any_res = true;
                    break;
                }
            }
            if (any_res) {
                JBUF_LIT(&jb, ",\"reserved\":{");
                bool first_r = true;
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    if (!lm->match.players[s].is_bot || !seat_alive(lm, s) ||
                        lm->seats[s].band_id >= 0 || !lm->seat_bot_bands[s][0]) continue;
                    if (!first_r) jbuf_char(&jb, ',');
                    first_r = false;
                    jbuf_str(&jb, lm->seat_bot_bands[s]);
                    jbuf_char(&jb, ':');
                    jbuf_str(&jb, lm->player_ids[s]);
                }
                jbuf_char(&jb, '}');
            }
        }
        if (is_free) {
            JBUF_LIT(&jb, ",\"free\":true,\"holds\":{");
            bool first_h = true;
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if (!seat_alive(lm, s) || lm->seats[s].band_id >= 0) continue;
                if (!lm->seat_band_hold[s][0]) continue;
                if (!first_h) jbuf_char(&jb, ',');
                first_h = false;
                jbuf_str(&jb, lm->player_ids[s]);
                jbuf_char(&jb, ':');
                jbuf_str(&jb, lm->seat_band_hold[s]);
            }
            jbuf_char(&jb, '}');
        }
        {
            bool any_focus = false;
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if (seat_alive(lm, s) && lm->seat_band_focus[s][0]) { any_focus = true; break; }
            }
            if (any_focus) {
                JBUF_LIT(&jb, ",\"focus\":{");
                bool first_f = true;
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    if (!seat_alive(lm, s) || !lm->seat_band_focus[s][0]) continue;
                    if (!first_f) jbuf_char(&jb, ',');
                    first_f = false;
                    jbuf_str(&jb, lm->player_ids[s]);
                    jbuf_char(&jb, ':');
                    jbuf_str(&jb, lm->seat_band_focus[s]);
                }
                jbuf_char(&jb, '}');
            }
        }
        jbuf_char(&jb, '}');
    }

    /* Conditional sp object during SP_DRAFT (real official 机变 cards via sh_match_rules_emit_sp_draft_json) */
    if (lm->phase == SH_PHASE_SP_DRAFT) {
        const char *pid_ptrs[SH_MAX_PLAYER_CAPACITY];
        for (int32_t s = 0; s < lm->match.num_players && s < SH_MAX_PLAYER_CAPACITY; s++) {
            pid_ptrs[s] = lm->player_ids[s];
        }
        JBUF_LIT(&jb, ",\"sp\":");
        if (lm->rules_rt && lm->rules_rt->sp.active) {
            char sp_stack[8192];
            size_t sp_len = sh_match_rules_emit_sp_draft_json(
                lm->rules_rt, pid_ptrs, sp_stack, sizeof(sp_stack));
            if (sp_len < sizeof(sp_stack)) {
                jbuf_raw(&jb, sp_stack, sp_len);
            } else {
                char *sp_heap = (char *)malloc(sp_len + 1u);
                if (sp_heap) {
                    size_t w = sh_match_rules_emit_sp_draft_json(
                        lm->rules_rt, pid_ptrs, sp_heap, sp_len + 1u);
                    jbuf_raw(&jb, sp_heap, w < sp_len ? w : sp_len);
                    free(sp_heap);
                } else {
                    JBUF_LIT(&jb, "null");
                }
            }
        } else {
            JBUF_LIT(&jb, "null");
        }
    }

    jbuf_char(&jb, '}');
    return jbuf_finish(&jb);
}

size_t sh_live_match_emit_private_json(const ShLiveMatch *lm, int32_t seat,
                                       char *buf, size_t cap) {
    if (!seat_valid(lm, seat)) return 0u;
    const ShMatchPlayer *p = &lm->match.players[seat];
    const ShLiveSeat *ls = &lm->seats[seat];
    const ShMatchCatalog *cat = lm->match.catalog;

    ShJsonBuf jb;
    jbuf_init(&jb, buf, cap);

    char mid_str[32];
    format_match_id_str(mid_str, lm->match.match_id);
    bool alive = (!p->eliminated && !ls->left);
    char bnd_tmp[32];
    const char *band_str = resolve_band_id_str(lm, seat, bnd_tmp);
    int32_t deploy_cnt = count_board_units_p(p);
    int32_t ref_price = (p->free_refreshes > 0) ? 0 : (cat ? cat->refresh_price : 2);
    int32_t upg_price = (p->level >= SH_MAX_TIERS) ? 0 : p->upgrade_price;

    JBUF_LIT(&jb, "{\"t\":\"m.private\",\"matchId\":");
    jbuf_str(&jb, mid_str);
    JBUF_LIT(&jb, ",\"seq\":");
    jbuf_u64(&jb, lm->seq);
    JBUF_LIT(&jb, ",\"playerId\":");
    jbuf_str(&jb, lm->player_ids[seat]);
    JBUF_LIT(&jb, ",\"ack\":");
    jbuf_u64(&jb, lm->last_ack[seat]);
    JBUF_LIT(&jb, ",\"seat\":");
    jbuf_i64(&jb, seat);
    JBUF_LIT(&jb, ",\"alive\":");
    jbuf_bool(&jb, alive);
    JBUF_LIT(&jb, ",\"pendingDeath\":");
    jbuf_bool(&jb, ls->pending_death);
    JBUF_LIT(&jb, ",\"revivalUnavailableReason\":");
    if (ls->revival_unavail_reason[0] != '\0') jbuf_str(&jb, ls->revival_unavail_reason);
    else JBUF_LIT(&jb, "null");
    if (ls->ai_takeover_round > 0) {
        JBUF_LIT(&jb, ",\"aiTakeoverRound\":");
        jbuf_i64(&jb, ls->ai_takeover_round);
    }
    if (ls->afk_warn) {
        JBUF_LIT(&jb, ",\"afkWarn\":true");
    }
    if (!alive && ls->out_result_json && ls->out_result_json[0] == '{') {
        JBUF_LIT(&jb, ",\"out\":");
        jbuf_raw(&jb, ls->out_result_json, strlen(ls->out_result_json));
    }
    if (!sh_phase_is_combat(lm->phase) && alive &&
        lm->seat_boss_partner[seat] >= 0 && seat_valid(lm, lm->seat_boss_partner[seat]) &&
        ((lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active)) {
        int32_t mate = lm->seat_boss_partner[seat];
        int32_t p_idx = lm->seat_boss_pair_idx[mate];
        char mate_side = (p_idx >= 0 && p_idx < lm->boss_pair_count && lm->boss_pairs[p_idx][1] == mate) ? 'R' : 'L';
        const ShMatchPlayer *mp = &lm->match.players[mate];
        JBUF_LIT(&jb, ",\"bossMate\":{\"playerId\":");
        jbuf_str(&jb, lm->player_ids[mate]);
        JBUF_LIT(&jb, ",\"side\":");
        jbuf_str(&jb, mate_side == 'R' ? "R" : "L");
        JBUF_LIT(&jb, ",\"units\":[");
        bool first_mu = true;
        for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
            const ShMatchUnit *mu = &mp->board[bi];
            if (!mu->active) continue;
            ShBossPlacement bp = sh_boss_field_placement(mate_side, mu->r, mu->c, mu->dir);
            if (!first_mu) jbuf_char(&jb, ',');
            first_mu = false;
            emit_prep_scout_unit_ex(&jb, lm, mate, mu, bp.col, bp.row, "board", true, (int32_t)bp.dir);
        }
        JBUF_LIT(&jb, "]}");
    }
    JBUF_LIT(&jb, ",\"lp\":");
    jbuf_i64(&jb, p->hp > 0 ? p->hp : 0);
    JBUF_LIT(&jb, ",\"funds\":");
    jbuf_i64(&jb, p->gold);
    JBUF_LIT(&jb, ",\"gold\":");
    jbuf_i64(&jb, p->gold);
    JBUF_LIT(&jb, ",\"level\":");
    jbuf_i64(&jb, p->level);
    JBUF_LIT(&jb, ",\"xp\":");
    jbuf_i64(&jb, p->xp);
    JBUF_LIT(&jb, ",\"upgradePrice\":");
    jbuf_i64(&jb, upg_price);
    JBUF_LIT(&jb, ",\"freeRefreshes\":");
    jbuf_i64(&jb, p->free_refreshes);
    JBUF_LIT(&jb, ",\"shopFrozen\":");
    jbuf_bool(&jb, p->shop_frozen != 0);
    JBUF_LIT(&jb, ",\"bandId\":");
    if (band_str) jbuf_str(&jb, band_str);
    else JBUF_LIT(&jb, "null");
    JBUF_LIT(&jb, ",\"band\":");
    jbuf_i64(&jb, ls->band_id);
    JBUF_LIT(&jb, ",\"sp\":");
    jbuf_i64(&jb, ls->sp_id);
    JBUF_LIT(&jb, ",\"choice\":");
    jbuf_i64(&jb, ls->choice_id);
    JBUF_LIT(&jb, ",\"watchSeat\":");
    jbuf_i64(&jb, ls->watch_seat);
    JBUF_LIT(&jb, ",\"ready\":");
    jbuf_bool(&jb, p->ready != 0);
    bool has_personal_choice = (lm->rules_rt && lm->rules_rt->seats[seat].personal_choice.active);
    JBUF_LIT(&jb, ",\"canReady\":");
    jbuf_bool(&jb, alive && lm->phase == SH_PHASE_PREP && !has_personal_choice);
    JBUF_LIT(&jb, ",\"personalChoice\":");
    if (has_personal_choice) {
        const ShPersonalBountyChoice *pc = &lm->rules_rt->seats[seat].personal_choice;
        JBUF_LIT(&jb, "{\"id\":");
        jbuf_str(&jb, pc->id);
        JBUF_LIT(&jb, ",\"round\":");
        jbuf_i64(&jb, pc->round);
        JBUF_LIT(&jb, ",\"sourceItemId\":");
        if (pc->source_item_id[0]) jbuf_str(&jb, pc->source_item_id);
        else JBUF_LIT(&jb, "null");
        JBUF_LIT(&jb, ",\"cards\":[");
        for (int32_t ci = 0; ci < pc->card_count && ci < SH_SP_PERSONAL_OFFER_SIZE; ci++) {
            if (ci > 0) jbuf_char(&jb, ',');
            const ShSpDraftCard *card = &pc->cards[ci];
            const char *ckind = (card->kind == SH_SP_CARD_BOUNTY) ? "bounty"
                              : (card->kind == SH_SP_CARD_TACTIC) ? "tactic"
                              : (card->kind == SH_SP_CARD_ITEM)   ? "item"
                                                                  : "chess";
            const char *cpay = (card->payout == SH_SP_PAYOUT_PERFECT) ? "perfect" : "kill";
            JBUF_LIT(&jb, "{\"idx\":");
            jbuf_i64(&jb, ci);
            JBUF_LIT(&jb, ",\"kind\":");
            jbuf_str(&jb, ckind);
            JBUF_LIT(&jb, ",\"id\":");
            jbuf_str(&jb, card->id);
            JBUF_LIT(&jb, ",\"name\":");
            jbuf_str(&jb, card->name[0] ? card->name : card->id);
            JBUF_LIT(&jb, ",\"desc\":");
            jbuf_str(&jb, card->desc);
            JBUF_LIT(&jb, ",\"descRaw\":");
            jbuf_str(&jb, card->desc_raw[0] ? card->desc_raw : card->desc);
            JBUF_LIT(&jb, ",\"tier\":");
            jbuf_i64(&jb, card->tier);
            if (card->coin > 0) {
                JBUF_LIT(&jb, ",\"coin\":");
                jbuf_i64(&jb, card->coin);
                JBUF_LIT(&jb, ",\"payout\":");
                jbuf_str(&jb, cpay);
            }
            if (card->rounds > 0) {
                JBUF_LIT(&jb, ",\"rounds\":");
                jbuf_i64(&jb, card->rounds);
            }
            if (card->enemy_key[0] != '\0') {
                JBUF_LIT(&jb, ",\"enemyKey\":");
                jbuf_str(&jb, card->enemy_key);
            }
            if (card->count > 0) {
                JBUF_LIT(&jb, ",\"count\":");
                jbuf_i64(&jb, card->count);
            }
            jbuf_char(&jb, '}');
        }
        JBUF_LIT(&jb, "]}");
    } else {
        JBUF_LIT(&jb, "null");
    }
    /* stashCount (temp/overflow slots occupied) & spBlocked (concurrent SP_DRAFT exhausted items) */
    {
        int32_t stash_n = 0;
        for (int32_t bi = 0; bi < SH_MATCH_BENCH_SLOTS; bi++) {
            if (p->bench[bi].active) stash_n++;
        }
        JBUF_LIT(&jb, ",\"stashCount\":");
        jbuf_i64(&jb, stash_n);
    }
    if (lm->phase == SH_PHASE_SP_DRAFT && lm->rules_rt && lm->rules_rt->sp.active && lm->rules_rt->sp.concurrent) {
        ShSharedItemPool *sip = sh_match_item_pool_for((ShMatchState *)&lm->match, seat);
        JBUF_LIT(&jb, ",\"spBlocked\":[");
        bool first_sb = true;
        for (int32_t ci = 0; ci < lm->rules_rt->sp.card_count; ci++) {
            const ShSpDraftCard *card = &lm->rules_rt->sp.cards[ci];
            bool blocked = card->sold_out;
            if (!blocked && card->kind == SH_SP_CARD_ITEM && sip) {
                for (int32_t ii = 0; ii < sip->num_items; ii++) {
                    char itmp[32];
                    if (strcmp(resolve_item_id_str(lm, ii, itmp), card->id) == 0) {
                        if (sh_item_pool_has_cap(sip, ii) && sh_item_pool_left(sip, ii) <= 0) {
                            blocked = true;
                        }
                        break;
                    }
                }
            }
            if (blocked) {
                if (!first_sb) jbuf_char(&jb, ',');
                first_sb = false;
                jbuf_i64(&jb, ci);
            }
        }
        jbuf_char(&jb, ']');
    }

    /* shop object */
    JBUF_LIT(&jb, ",\"shop\":{\"level\":");
    jbuf_i64(&jb, p->level);
    JBUF_LIT(&jb, ",\"maxLevel\":");
    jbuf_i64(&jb, SH_MAX_TIERS);
    JBUF_LIT(&jb, ",\"upgradePrice\":");
    jbuf_i64(&jb, upg_price);
    JBUF_LIT(&jb, ",\"refreshPrice\":");
    jbuf_i64(&jb, ref_price);
    JBUF_LIT(&jb, ",\"freeRefreshes\":");
    jbuf_i64(&jb, p->free_refreshes);
    JBUF_LIT(&jb, ",\"frozen\":");
    jbuf_bool(&jb, p->shop_frozen != 0);
    JBUF_LIT(&jb, ",\"refreshSeq\":");
    jbuf_u64(&jb, p->refresh_seq);
    JBUF_LIT(&jb, ",\"specialRefresh\":false,\"specialRefreshArmed\":");
    jbuf_bool(&jb, lm->rules_rt != NULL && lm->rules_rt->seats[seat].bond_refresh_count > 0);
    JBUF_LIT(&jb, ",\"layout\":{\"chess\":");
    jbuf_u64(&jb, p->shop_chess_slots);
    JBUF_LIT(&jb, ",\"item\":");
    jbuf_u64(&jb, p->shop_item_slots);
    JBUF_LIT(&jb, "},\"next\":");
    if (p->level >= SH_MAX_TIERS) {
        JBUF_LIT(&jb, "null");
    } else {
        int32_t nl = p->level + 1;
        uint8_t next_chess = (cat && nl <= SH_MAX_TIERS) ? cat->shop_chess_by_level[nl] : p->shop_chess_slots;
        uint8_t next_item = (cat && nl <= SH_MAX_TIERS) ? cat->shop_item_by_level[nl] : p->shop_item_slots;
        int32_t next_upg = 0;
        if (cat && nl < SH_MAX_TIERS) {
            next_upg = cat->upgrade_prices[nl];
        }
        JBUF_LIT(&jb, "{\"layout\":{\"chess\":");
        jbuf_u64(&jb, next_chess);
        JBUF_LIT(&jb, ",\"item\":");
        jbuf_u64(&jb, next_item);
        JBUF_LIT(&jb, "},\"upgradePrice\":");
        jbuf_i64(&jb, next_upg);
        jbuf_char(&jb, '}');
    }

    JBUF_LIT(&jb, ",\"slots\":[");
    int32_t shop_n = (int32_t)p->shop_chess_slots + (int32_t)p->shop_item_slots;
    if (shop_n > SH_MATCH_SHOP_SLOTS) shop_n = SH_MATCH_SHOP_SLOTS;
    for (int32_t i = 0; i < shop_n; i++) {
        if (i > 0) jbuf_char(&jb, ',');
        const ShShopSlot *sl = &p->shop[i];
        if (sl->kind == SH_SLOT_EMPTY || sl->chess_idx < 0) {
            JBUF_LIT(&jb, "null");
            continue;
        }
        bool is_item = (sl->kind == SH_SLOT_ITEM);
        char sid_tmp[32];
        const char *sid_str = is_item
                                  ? resolve_item_id_str(lm, sl->chess_idx, sid_tmp)
                                  : resolve_chess_id_str(lm, sl->chess_idx, sid_tmp);
        int32_t base_price = sl->price;
        if (is_item) {
            if (cat && sl->chess_idx < SH_MAX_ITEM_DEFS && cat->item_prices[sl->chess_idx] > 0) {
                base_price = cat->item_prices[sl->chess_idx];
            }
        } else if (cat && sl->chess_idx < cat->num_chess && cat->chess[sl->chess_idx].price > 0) {
            base_price = cat->chess[sl->chess_idx].price;
        }
        JBUF_LIT(&jb, "{\"slot\":");
        jbuf_i64(&jb, i);
        JBUF_LIT(&jb, ",\"kind\":");
        jbuf_str(&jb, is_item ? "item" : "chess");
        JBUF_LIT(&jb, ",\"id\":");
        jbuf_str(&jb, sid_str);
        JBUF_LIT(&jb, ",\"chessIdx\":");
        jbuf_i64(&jb, sl->chess_idx);
        JBUF_LIT(&jb, ",\"price\":");
        jbuf_i64(&jb, sl->price);
        JBUF_LIT(&jb, ",\"basePrice\":");
        jbuf_i64(&jb, base_price);
        JBUF_LIT(&jb, ",\"sold\":");
        jbuf_bool(&jb, sl->bought != 0);
        JBUF_LIT(&jb, ",\"bought\":");
        jbuf_bool(&jb, sl->bought != 0);
        JBUF_LIT(&jb, ",\"frozen\":");
        jbuf_bool(&jb, sl->locked != 0);
        JBUF_LIT(&jb, ",\"locked\":");
        jbuf_bool(&jb, sl->locked != 0);
        jbuf_char(&jb, '}');
    }
    JBUF_LIT(&jb, "],\"rewardOffer\":");
    if (lm->rules_rt && seat >= 0 && seat < SH_MAX_PLAYER_CAPACITY &&
        lm->rules_rt->seats[seat].offer_count > 0) {
        const ShRuleOffer *off = &lm->rules_rt->seats[seat].offers[0];
        JBUF_LIT(&jb, "{\"tier\":");
        jbuf_i64(&jb, off->tier > 0 ? off->tier : 1);
        JBUF_LIT(&jb, ",\"source\":");
        jbuf_str(&jb, strcmp(off->source, "merge") == 0 ? "merge" : "special");
        JBUF_LIT(&jb, ",\"label\":");
        if (off->source[0] && strcmp(off->source, "merge") != 0) jbuf_str(&jb, off->source);
        else JBUF_LIT(&jb, "null");
        JBUF_LIT(&jb, ",\"queued\":");
        jbuf_i64(&jb, lm->rules_rt->seats[seat].offer_count - 1);
        JBUF_LIT(&jb, ",\"slots\":[");
        for (int32_t k = 0; k < off->count && k < SH_RULES_MAX_OFFER_CARDS; k++) {
            if (k > 0) jbuf_char(&jb, ',');
            JBUF_LIT(&jb, "{\"kind\":");
            jbuf_str(&jb, off->kind == 2 ? "item" : "chess");
            JBUF_LIT(&jb, ",\"id\":");
            jbuf_str(&jb, off->ids[k]);
            JBUF_LIT(&jb, ",\"price\":0,\"sold\":false}");
        }
        JBUF_LIT(&jb, "]}}");
    } else {
        JBUF_LIT(&jb, "null}");
    }

    /* hand (10-slot indexed array), temp (5), bench, board */
    JBUF_LIT(&jb, ",\"hand\":");
    emit_hand_array(&jb, lm, seat, p);
    JBUF_LIT(&jb, ",\"temp\":");
    emit_temp_array(&jb, lm, seat, p);
    JBUF_LIT(&jb, ",\"bench\":");
    emit_unit_array(&jb, lm, seat, p->bench, SH_MATCH_BENCH_SLOTS, false, 0);
    JBUF_LIT(&jb, ",\"board\":");
    emit_unit_array(&jb, lm, seat, p->board, SH_MATCH_BOARD_SLOTS, true, 0);

    /* boardOps (「同盟盟约速查」 own board operators, v0.4.1 includes eq:[0|1,...]) */
    JBUF_LIT(&jb, ",\"boardOps\":[");
    if (alive) {
        bool first_bo = true;
        for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
            const ShMatchUnit *u = &p->board[i];
            if (!u->active || u->kind != SH_PIECE_CHESS) continue;
            if (!first_bo) jbuf_char(&jb, ',');
            first_bo = false;
            char cid_tmp[32];
            const char *cid_s = resolve_chess_id_str(lm, u->chess_idx, cid_tmp);
            const char *out_id = cid_s;
            if (lm->data_store) {
                int32_t dci = sh_data_find_chess(lm->data_store, cid_s);
                if (dci >= 0 && lm->data_store->chess[dci].char_id[0] != '\0') {
                    out_id = lm->data_store->chess[dci].char_id;
                }
            }
            JBUF_LIT(&jb, "{\"id\":");
            jbuf_str(&jb, out_id);
            if (u->star >= 2) {
                JBUF_LIT(&jb, ",\"golden\":1");
            }
            if (u->item_count > 0) {
                JBUF_LIT(&jb, ",\"eq\":[");
                for (int32_t k = 0; k < u->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
                    if (k > 0) jbuf_char(&jb, ',');
                    int32_t is_fused = 0;
                    if (lm->data_store) {
                        char itmp[32];
                        const char *iid_s = resolve_item_id_str(lm, u->items[k], itmp);
                        int32_t dii = sh_data_find_item(lm->data_store, iid_s);
                        if (dii >= 0 && lm->data_store->items[dii].is_golden) is_fused = 1;
                    }
                    jbuf_i64(&jb, is_fused);
                }
                jbuf_char(&jb, ']');
            }
            jbuf_char(&jb, '}');
        }
    }
    /* prepMapChars (外勤医疗 reserve medic — granted only when a seat picked band_amedic) */
    JBUF_LIT(&jb, "],\"prepMapChars\":[");
    bool medic_granted = false;
    for (int32_t ms = 0; ms < lm->match.num_players; ms++) {
        char mb_tmp[32];
        const char *mb = resolve_band_id_str(lm, ms, mb_tmp);
        if (mb && strcmp(mb, "band_amedic") == 0) {
            medic_granted = true;
            break;
        }
    }
    if (alive && medic_granted && lm->phase == SH_PHASE_PREP && lm->data_store &&
        strstr(lm->stage_id, "_m05") == NULL &&
        strstr(lm->stage_id, "_m06") == NULL &&
        strstr(lm->stage_id, "_m07") == NULL &&
        strstr(lm->stage_id, "escaped") == NULL) {
        const char *mname = "外勤医疗";
        int64_t mhp = 1600;
        for (int32_t ti = 0; ti < lm->data_store->token_count; ti++) {
            if (strcmp(lm->data_store->tokens[ti].token_id, "char_605_cmedic") == 0) {
                if (lm->data_store->tokens[ti].name[0] != '\0') {
                    mname = lm->data_store->tokens[ti].name;
                }
                if (lm->data_store->tokens[ti].base.max_hp > 0.0) {
                    mhp = lm_round_i64(lm->data_store->tokens[ti].base.max_hp);
                }
                break;
            }
        }
        int32_t muid = -seat - 1;
        JBUF_LIT(&jb, "{\"id\":");
        jbuf_i64(&jb, muid);
        JBUF_LIT(&jb, ",\"uid\":");
        jbuf_i64(&jb, muid);
        JBUF_LIT(&jb, ",\"kind\":\"token\",\"side\":\"ally\",\"ownerId\":");
        jbuf_str(&jb, lm->player_ids[seat]);
        JBUF_LIT(&jb, ",\"defId\":\"char_605_cmedic\",\"area\":\"board\",\"name\":");
        jbuf_str(&jb, mname);
        JBUF_LIT(&jb, ",\"tier\":1,\"golden\":false,\"spine\":\"char_605_cmedic\","
                      "\"avatar\":\"char_605_cmedic\",\"x\":2,\"y\":10,\"dir\":\"RIGHT\","
                      "\"facing\":1,\"maxHp\":");
        jbuf_i64(&jb, mhp);
        jbuf_char(&jb, '}');
    }
    JBUF_LIT(&jb, "],\"deployCap\":");
    jbuf_i64(&jb, p->deploy_cap);
    JBUF_LIT(&jb, ",\"deployCount\":");
    jbuf_i64(&jb, deploy_cnt);
    JBUF_LIT(&jb, ",\"bonds\":");
    emit_bond_array(&jb, lm, p, true, false);
    JBUF_LIT(&jb, ",\"effects\":[");
    {
        bool first_eff = true;
        if (band_str) {
            const char *eff_id = band_str;
            const char *eff_name = band_str;
            const char *eff_desc = "";
            if (lm->rules_catalog) {
                int32_t bi = sh_rules_find_band(lm->rules_catalog, band_str);
                if (bi >= 0 && bi < lm->rules_catalog->band_count) {
                    const ShBandRuleDef *bd = &lm->rules_catalog->bands[bi];
                    if (bd->effect_id[0] != '\0') eff_id = bd->effect_id;
                    if (bd->effect_name[0] != '\0') eff_name = bd->effect_name;
                    else if (bd->name[0] != '\0') eff_name = bd->name;
                    if (bd->desc[0] != '\0') eff_desc = bd->desc;
                }
            } else if (lm->data_store) {
                for (int32_t bi = 0; bi < lm->data_store->band_count; bi++) {
                    if (strcmp(lm->data_store->bands[bi].band_id, band_str) == 0) {
                        if (lm->data_store->bands[bi].effect_id[0] != '\0') eff_id = lm->data_store->bands[bi].effect_id;
                        if (lm->data_store->bands[bi].name[0] != '\0') eff_name = lm->data_store->bands[bi].name;
                        break;
                    }
                }
            }
            first_eff = false;
            JBUF_LIT(&jb, "{\"id\":");
            jbuf_str(&jb, eff_id);
            JBUF_LIT(&jb, ",\"name\":");
            jbuf_str(&jb, eff_name);
            JBUF_LIT(&jb, ",\"desc\":");
            jbuf_str(&jb, eff_desc);
            JBUF_LIT(&jb, ",\"iconKind\":\"band\",\"iconId\":");
            jbuf_str(&jb, band_str);
            jbuf_char(&jb, '}');
        }
        if (lm->rules_rt && seat >= 0 && seat < SH_MAX_PLAYER_CAPACITY) {
            const ShRulesSeatState *rst = &lm->rules_rt->seats[seat];
            for (int32_t ei = 0; ei < rst->effect_count && ei < SH_RULES_MAX_EFFECTS; ei++) {
                const ShRuleEffectRef *ef = &rst->effects[ei];
                if (!ef->key[0] && !ef->name[0]) continue;
                if (!first_eff) jbuf_char(&jb, ',');
                first_eff = false;
                JBUF_LIT(&jb, "{\"id\":");
                jbuf_str(&jb, ef->key[0] ? ef->key : ef->name);
                JBUF_LIT(&jb, ",\"name\":");
                jbuf_str(&jb, ef->name[0] ? ef->name : ef->key);
                JBUF_LIT(&jb, ",\"desc\":");
                jbuf_str(&jb, ef->name[0] ? ef->name : ef->key);
                JBUF_LIT(&jb, ",\"iconKind\":\"choice\",\"iconId\":");
                jbuf_str(&jb, ef->key[0] ? ef->key : "choice");
                if (ef->counter > 0) {
                    JBUF_LIT(&jb, ",\"counter\":");
                    jbuf_i64(&jb, ef->counter);
                }
                jbuf_char(&jb, '}');
            }
            for (int32_t bi = 0; bi < rst->bounty_count && bi < SH_RULES_MAX_BOUNTIES; bi++) {
                const ShActiveBounty *bt = &rst->bounties[bi];
                if (!first_eff) jbuf_char(&jb, ',');
                first_eff = false;
                JBUF_LIT(&jb, "{\"id\":");
                jbuf_str(&jb, bt->card.id[0] ? bt->card.id : "bounty");
                JBUF_LIT(&jb, ",\"name\":");
                jbuf_str(&jb, bt->card.name[0] ? bt->card.name : "悬赏");
                JBUF_LIT(&jb, ",\"desc\":");
                jbuf_str(&jb, bt->card.desc[0] ? bt->card.desc : bt->card.desc_raw);
                JBUF_LIT(&jb, ",\"iconKind\":\"choice\",\"iconId\":");
                jbuf_str(&jb, bt->card.id[0] ? bt->card.id : "bounty");
                if (bt->rounds_left < 90) {
                    JBUF_LIT(&jb, ",\"counter\":");
                    jbuf_i64(&jb, bt->rounds_left);
                }
                jbuf_char(&jb, '}');
            }
        }
    }
    JBUF_LIT(&jb, "],\"nextEnemies\":");
    emit_next_enemies_array(&jb, lm, seat);
    JBUF_LIT(&jb, ",\"loadout\":");
    jbuf_raw(&jb, (lm->seat_loadout_json[seat] && lm->seat_loadout_json[seat][0]) ? lm->seat_loadout_json[seat] : "{}",
             strlen((lm->seat_loadout_json[seat] && lm->seat_loadout_json[seat][0]) ? lm->seat_loadout_json[seat] : "{}"));
    JBUF_LIT(&jb, ",\"skins\":");
    jbuf_raw(&jb, (lm->seat_skins_json[seat] && lm->seat_skins_json[seat][0]) ? lm->seat_skins_json[seat] : "{}",
             strlen((lm->seat_skins_json[seat] && lm->seat_skins_json[seat][0]) ? lm->seat_skins_json[seat] : "{}"));
    JBUF_LIT(&jb, ",\"ops\":");
    jbuf_raw(&jb, (lm->seat_ops_json[seat] && lm->seat_ops_json[seat][0]) ? lm->seat_ops_json[seat] : "{}",
             strlen((lm->seat_ops_json[seat] && lm->seat_ops_json[seat][0]) ? lm->seat_ops_json[seat] : "{}"));
    JBUF_LIT(&jb, ",\"standIns\":");
    jbuf_raw(&jb, (lm->seat_not_owned_json[seat] && lm->seat_not_owned_json[seat][0]) ? lm->seat_not_owned_json[seat] : "[]",
             strlen((lm->seat_not_owned_json[seat] && lm->seat_not_owned_json[seat][0]) ? lm->seat_not_owned_json[seat] : "[]"));
    /* Emit ONLY resolved active DIY slots (never leaking diyBench_* keys) */
    JBUF_LIT(&jb, ",\"diy\":{");
    if (ls->diy_active_count > 0) {
        for (int32_t ai = 0; ai < ls->diy_active_count; ai++) {
            if (ai > 0) jbuf_char(&jb, ',');
            jbuf_str(&jb, ls->diy_active_slot[ai]);
            JBUF_LIT(&jb, ":{\"charId\":");
            jbuf_str(&jb, ls->diy_active_char[ai]);
            if (ls->diy_active_skill[ai] >= 0) {
                JBUF_LIT(&jb, ",\"skillIndex\":");
                jbuf_i64(&jb, ls->diy_active_skill[ai]);
            }
            if (ls->diy_active_equip[ai][0] != '\0') {
                JBUF_LIT(&jb, ",\"uniEquipId\":");
                jbuf_str(&jb, ls->diy_active_equip[ai]);
            }
            jbuf_char(&jb, '}');
        }
    }
    JBUF_LIT(&jb, "},\"diyBanned\":[");
    {
        bool first_db = true;
        for (int32_t ai = 0; ai < ls->diy_active_count; ai++) {
            if (!ls->diy_active_banned[ai]) continue;
            if (!first_db) jbuf_char(&jb, ',');
            first_db = false;
            jbuf_str(&jb, ls->diy_active_slot[ai]);
        }
    }
    jbuf_char(&jb, ']');
    if (lm->phase == SH_PHASE_INFO_CHECK && lm->seat_diy_json[seat] && lm->seat_diy_json[seat][0] == '{') {
        ShDiyLoadout preset;
        lm_parse_seat_diy_preset(lm, seat, &preset);
        bool has_choice = false;
        int32_t tier_cands[2] = { 0, 0 };
        int32_t tier_slots[2] = { 0, 0 };
        for (int32_t ti = 0; ti < 2; ti++) {
            int32_t tier = (ti == 0) ? 5 : 6;
            if (lm->rules_catalog) {
                for (int32_t si = 0; si < lm->rules_catalog->diy.slot_count; si++) {
                    if (lm->rules_catalog->diy.slots[si].tier == tier) tier_slots[ti]++;
                }
            }
            if (tier_slots[ti] <= 0) tier_slots[ti] = 2;
            for (int32_t pi = 0; pi < preset.pick_count; pi++) {
                if (lm_diy_tier_of_slot_key(lm, preset.picks[pi].slot_key) == tier) tier_cands[ti]++;
            }
            if (tier_cands[ti] > tier_slots[ti]) has_choice = true;
        }
        if (has_choice) {
            JBUF_LIT(&jb, ",\"diyChoice\":{\"tiers\":[");
            bool first_t = true;
            for (int32_t ti = 0; ti < 2; ti++) {
                if (tier_cands[ti] <= tier_slots[ti]) continue;
                int32_t tier = (ti == 0) ? 5 : 6;
                if (!first_t) jbuf_char(&jb, ',');
                first_t = false;
                JBUF_LIT(&jb, "{\"tier\":");
                jbuf_i64(&jb, tier);
                JBUF_LIT(&jb, ",\"slots\":");
                jbuf_i64(&jb, tier_slots[ti]);
                JBUF_LIT(&jb, ",\"candidates\":[");
                bool first_cd = true;
                for (int32_t pass = 0; pass < 2; pass++) {
                    for (int32_t pi = 0; pi < preset.pick_count; pi++) {
                        if (lm_diy_tier_of_slot_key(lm, preset.picks[pi].slot_key) != tier) continue;
                        bool bench = (strncmp(preset.picks[pi].slot_key, "diyBench_", 9) == 0);
                        if ((pass == 0 && bench) || (pass == 1 && !bench)) continue;
                        if (!first_cd) jbuf_char(&jb, ',');
                        first_cd = false;
                        char bb[4][32];
                        int32_t bbc = 0;
                        bool is_off = lm_diy_char_off_status(lm, preset.picks[pi].char_id, bb, &bbc);
                        JBUF_LIT(&jb, "{\"charId\":");
                        jbuf_str(&jb, preset.picks[pi].char_id);
                        if (preset.picks[pi].skill_index >= 0) {
                            JBUF_LIT(&jb, ",\"skillIndex\":");
                            jbuf_i64(&jb, preset.picks[pi].skill_index);
                        }
                        if (preset.picks[pi].uni_equip_id[0]) {
                            JBUF_LIT(&jb, ",\"uniEquipId\":");
                            jbuf_str(&jb, preset.picks[pi].uni_equip_id);
                        }
                        if (bbc > 0) {
                            JBUF_LIT(&jb, ",\"banned\":[");
                            for (int32_t bi = 0; bi < bbc; bi++) {
                                if (bi > 0) jbuf_char(&jb, ',');
                                jbuf_str(&jb, bb[bi]);
                            }
                            jbuf_char(&jb, ']');
                        }
                        if (is_off) JBUF_LIT(&jb, ",\"off\":true");
                        jbuf_char(&jb, '}');
                    }
                }
                JBUF_LIT(&jb, "],\"chosen\":[");
                const char (*ch_arr)[SH_LIVE_ID_MAX] = (tier == 5) ? ls->diy_chosen_t5 : ls->diy_chosen_t6;
                int32_t ch_cnt = (tier == 5) ? ls->diy_chosen_t5_cnt : ls->diy_chosen_t6_cnt;
                for (int32_t ci = 0; ci < ch_cnt; ci++) {
                    if (ci > 0) jbuf_char(&jb, ',');
                    jbuf_str(&jb, ch_arr[ci]);
                }
                JBUF_LIT(&jb, "],\"picked\":");
                jbuf_bool(&jb, tier == 5 ? ls->diy_picked_t5 : ls->diy_picked_t6);
                jbuf_char(&jb, '}');
            }
            JBUF_LIT(&jb, "]}");
        }
    }
    if (lm->cfg.has_diy_bring || ls->diy_bring_confirmed) {
        JBUF_LIT(&jb, ",\"diyBring\":");
        if (ls->diy_bring_confirmed) {
            const char *dbj = ls->diy_bring_json[0] ? ls->diy_bring_json : "[]";
            jbuf_raw(&jb, dbj, strlen(dbj));
        } else {
            JBUF_LIT(&jb, "null");
        }
    }
    if (lm->rules_rt) {
        char cmd_buf[4096];
        bool cmd_gated = (lm->phase != SH_PHASE_PREP || p->ready != 0 || !alive);
        size_t cmd_len = sh_band_emit_command_json(lm->rules_rt, seat, cmd_gated, cmd_buf, sizeof(cmd_buf));
        if (cmd_len > 0u && cmd_len < sizeof(cmd_buf)) {
            JBUF_LIT(&jb, ",\"command\":");
            jbuf_raw(&jb, cmd_buf, cmd_len);
        } else {
            JBUF_LIT(&jb, ",\"command\":null");
        }
        char cd_buf[2048];
        size_t cd_len = sh_band_emit_command_draft_json(lm->rules_rt, seat, cd_buf, sizeof(cd_buf));
        if (cd_len > 0u && cd_len < sizeof(cd_buf)) {
            JBUF_LIT(&jb, ",\"commandDraft\":");
            jbuf_raw(&jb, cd_buf, cd_len);
        }
    }
    if (lm->phase == SH_PHASE_PREP && alive) {
        JBUF_LIT(&jb, ",\"layerForecast\":");
        emit_layer_forecast_obj(&jb, lm, seat);
    }
    if (!p->is_bot && alive && ls->connected &&
        lm->match.num_players >= 2 &&
        (lm->cfg.exp_flags & SH_EXP_DISABLE_SHARED) == 0u) {
        ShSharedPool *sp = sh_match_pool_for((ShMatchState *)&lm->match, seat);
        ShSharedItemPool *sip = sh_match_item_pool_for((ShMatchState *)&lm->match, seat);
        JBUF_LIT(&jb, ",\"poolLeft\":{\"chess\":{");
        bool first_c = true;
        if (sp && lm->match.catalog) {
            int32_t nc = sp->num_chess;
            if (nc > lm->match.catalog->num_chess) nc = lm->match.catalog->num_chess;
            for (int32_t ci = 0; ci < nc; ci++) {
                if (!sh_pool_has(sp, ci)) continue;
                char ctmp[32];
                const char *cid_s = resolve_chess_id_str(lm, ci, ctmp);
                if (!cid_s || !cid_s[0]) continue;
                if (!first_c) jbuf_char(&jb, ',');
                first_c = false;
                jbuf_str(&jb, cid_s);
                jbuf_char(&jb, ':');
                jbuf_i64(&jb, sh_pool_left(sp, ci));
            }
        }
        JBUF_LIT(&jb, "},\"items\":{");
        bool first_i = true;
        if (sip) {
            for (int32_t ii = 0; ii < sip->num_items; ii++) {
                if (!sh_item_pool_has_cap(sip, ii)) continue;
                char itmp[32];
                const char *iid_s = resolve_item_id_str(lm, ii, itmp);
                if (!iid_s || !iid_s[0]) continue;
                if (!first_i) jbuf_char(&jb, ',');
                first_i = false;
                jbuf_str(&jb, iid_s);
                jbuf_char(&jb, ':');
                jbuf_i64(&jb, sh_item_pool_left(sip, ii));
            }
        }
        JBUF_LIT(&jb, "}}");
    }

    JBUF_LIT(&jb, ",\"stats\":{\"dmgDealt\":");
    jbuf_i64(&jb, lm_round_i64(ls->total_dmg_dealt));
    JBUF_LIT(&jb, ",\"kills\":");
    jbuf_i64(&jb, ls->total_kills);
    JBUF_LIT(&jb, ",\"leaks\":");
    jbuf_i64(&jb, ls->total_leaks);
    JBUF_LIT(&jb, ",\"gold\":");
    jbuf_i64(&jb, ls->gold_spent);
    JBUF_LIT(&jb, ",\"refreshes\":");
    jbuf_i64(&jb, ls->refreshes);
    JBUF_LIT(&jb, ",\"merges\":");
    jbuf_i64(&jb, ls->merges);
    JBUF_LIT(&jb, "}}");

    return jbuf_finish(&jb);
}

size_t sh_live_match_emit_b_start_json(const ShLiveMatch *lm, int32_t seat,
                                       int64_t now_ms, char *buf, size_t cap) {
    if (!seat_valid(lm, seat)) return 0u;
    const ShMatchPlayer *p = &lm->match.players[seat];
    const ShLiveSeat *ls = &lm->seats[seat];
    const ShBattle *b = lm->battles[seat];
    bool is_boss = (b ? (b->cfg.kind == SH_BATTLE_BOSS)
                      : (lm->boss_round > 0 && lm->round == lm->boss_round));
    const char *kind_str = is_boss ? "boss" : "normal";

    char fid[64];
    format_seat_field_id(fid, lm, seat);
    char bid[64];
    format_battle_id_str(bid, lm, seat);
    char bnd_tmp[32];
    const char *band_str = resolve_band_id_str(lm, seat, bnd_tmp);

    ShJsonBuf jb;
    jbuf_init(&jb, buf, cap);

    JBUF_LIT(&jb, "{\"t\":\"b.start\",\"battleId\":");
    jbuf_str(&jb, bid);
    JBUF_LIT(&jb, ",\"fieldId\":");
    jbuf_str(&jb, fid);
    JBUF_LIT(&jb, ",\"kind\":");
    jbuf_str(&jb, kind_str);

    /* spec object */
    JBUF_LIT(&jb, ",\"spec\":{\"battleId\":");
    jbuf_str(&jb, bid);
    JBUF_LIT(&jb, ",\"fieldId\":");
    jbuf_str(&jb, fid);
    JBUF_LIT(&jb, ",\"kind\":");
    jbuf_str(&jb, kind_str);
    JBUF_LIT(&jb, ",\"stageId\":");
    jbuf_str(&jb, lm->stage_id);
    JBUF_LIT(&jb, ",\"modeId\":");
    jbuf_str(&jb, lm->mode_id);
    JBUF_LIT(&jb, ",\"difficulty\":");
    jbuf_str(&jb, lm->difficulty);
    if (lm->version_str[0] != '\0' && strcmp(lm->version_str, "act2autochess") != 0) {
        JBUF_LIT(&jb, ",\"version\":");
        jbuf_str(&jb, lm->version_str);
    }
    if (lm->cs_str[0] != '\0') {
        JBUF_LIT(&jb, ",\"cs\":");
        jbuf_str(&jb, lm->cs_str);
    }
    JBUF_LIT(&jb, ",\"round\":");
    jbuf_i64(&jb, lm->round);
    JBUF_LIT(&jb, ",\"seed\":");
    jbuf_u64(&jb, b ? b->cfg.seed : lm->match_seed);
    JBUF_LIT(&jb, ",\"timeLimit\":");
    jbuf_f3(&jb, b ? b->cfg.time_limit : lm->cfg.battle_time_limit);
    JBUF_LIT(&jb, ",\"rect\":");
    ShBattleKind bkind = b ? b->cfg.kind : (is_boss ? SH_BATTLE_BOSS : SH_BATTLE_NORMAL);
    emit_battle_rect_json(&jb, bkind);
    JBUF_LIT(&jb, ",\"players\":[{\"playerId\":");
    jbuf_str(&jb, lm->player_ids[seat]);
    JBUF_LIT(&jb, ",\"seat\":");
    jbuf_i64(&jb, seat);
    JBUF_LIT(&jb, ",\"side\":\"L\",\"colOffset\":0,\"bandId\":");
    if (band_str) jbuf_str(&jb, band_str);
    else JBUF_LIT(&jb, "null");
    JBUF_LIT(&jb, ",\"board\":");
    emit_unit_array(&jb, lm, seat, p->board, SH_MATCH_BOARD_SLOTS, true, 0);
    JBUF_LIT(&jb, ",\"bonds\":");
    emit_bond_array(&jb, lm, p, false, false);
    JBUF_LIT(&jb, "}],\"boss\":");
    if (is_boss) {
        JBUF_LIT(&jb, "{\"bossId\":");
        jbuf_str(&jb, lm->boss_id);
        JBUF_LIT(&jb, ",\"poolHp\":");
        jbuf_i64(&jb, lm_round_i64(lm->shared_boss_hp > 0.0 ? lm->shared_boss_hp : 0.0));
        JBUF_LIT(&jb, ",\"poolMax\":");
        jbuf_i64(&jb, lm_round_i64(lm->shared_boss_max_hp));
        jbuf_char(&jb, '}');
    } else {
        JBUF_LIT(&jb, "null");
    }
    JBUF_LIT(&jb, ",\"waves\":[]}");

    JBUF_LIT(&jb, ",\"authoritative\":false,\"startAt\":");
    jbuf_i64(&jb, lm->phase_started_ms);
    JBUF_LIT(&jb, ",\"serverNow\":");
    jbuf_i64(&jb, now_ms);
    JBUF_LIT(&jb, ",\"elapsed\":");
    jbuf_f3(&jb, b ? b->time : 0.0);
    JBUF_LIT(&jb, ",\"speed\":");
    jbuf_i64(&jb, lm->data_store ? ((int64_t)lm->combat_speed * 2) : (int64_t)lm->combat_speed);
    JBUF_LIT(&jb, ",\"watch\":false,\"done\":");
    jbuf_bool(&jb, b ? b->finished : ls->battle_done);
    jbuf_char(&jb, '}');

    return jbuf_finish(&jb);
}

static void emit_battle_unit_info_json(ShJsonBuf *jb, const ShLiveMatch *lm,
                                       const ShBattle *b, int32_t seat,
                                       const ShUnit *u) {
    const char *kind_s = (u->side == SH_SIDE_ENEMY) ? "enemy"
                       : (u->kind == SH_KIND_TOKEN)  ? "token"
                       : (u->kind == SH_KIND_DEVICE) ? "device"
                                                     : "op";
    const char *side_s = (u->side == SH_SIDE_ENEMY) ? "enemy" : "ally";
    const char *dir_s  = (u->dir == SH_DIR_UP)    ? "UP"
                       : (u->dir == SH_DIR_DOWN)  ? "DOWN"
                       : (u->dir == SH_DIR_LEFT)  ? "LEFT"
                                                  : "RIGHT";
    int32_t facing = (u->dir == SH_DIR_LEFT) ? -1 : 1;

    char id_tmp[32];
    const char *def_str = NULL;
    const char *name_str = NULL;
    const char *spine_str = NULL;
    const char *avatar_str = NULL;
    const char *char_id_str = NULL;
    bool golden = false;
    bool elite = false;
    bool is_boss = u->is_boss;
    int32_t tier = 1;
    const ShMatchUnit *board_mu = NULL;

    if (u->side == SH_SIDE_ENEMY) {
        /* Enemy lookup MUST use lm->data_store->enemies[], NEVER sh_gd_get_unit(lm->gd, ...) */
        const ShEnemyDef *ed = (lm->data_store && u->def_id >= 0 &&
                                u->def_id < lm->data_store->enemy_count)
                                   ? &lm->data_store->enemies[u->def_id]
                                   : NULL;
        if (ed && ed->key[0] != '\0') {
            def_str = ed->key;
            name_str = ed->name[0] != '\0' ? ed->name : ed->key;
            spine_str = ed->key;
            avatar_str = ed->key;
            elite = (ed->rank == SH_RANK_ELITE);
            is_boss = u->is_boss || (ed->rank == SH_RANK_BOSS);
            tier = is_boss ? 3 : (elite ? 2 : 1);
        } else {
            ShJsonBuf tmp;
            jbuf_init(&tmp, id_tmp, sizeof(id_tmp));
            JBUF_LIT(&tmp, "enemy_");
            jbuf_i64(&tmp, u->def_id);
            jbuf_finish(&tmp);
            def_str = id_tmp;
            name_str = id_tmp;
            spine_str = id_tmp;
            avatar_str = id_tmp;
            const ShUnitBase *ub = sh_unit_base_ro(b, u);
            elite = (ub && ub->rank == SH_RANK_ELITE);
            tier = is_boss ? 3 : (elite ? 2 : 1);
        }
    } else {
        /* Ally lookup: ShGameData + ShDataStore chess record for charId / name / golden */
        const ShUnitDefEntry *def = (lm->gd && u->def_id >= 0) ? sh_gd_get_unit(lm->gd, u->def_id) : NULL;
        const ShDataChessDef *dch = NULL;
        if (lm->data_store && def && def->id_str[0] != '\0') {
            int32_t dci = sh_data_find_chess(lm->data_store, def->id_str);
            if (dci >= 0) dch = &lm->data_store->chess[dci];
        }
        /* Match board piece for uid, golden status, and equipped items (uid match works on boss/hidden coords!) */
        if (seat >= 0 && seat < lm->match.num_players && u->kind == SH_KIND_OP) {
            const ShMatchPlayer *mp = &lm->match.players[seat];
            for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
                const ShMatchUnit *mu = &mp->board[i];
                if (!mu->active || mu->kind != SH_PIECE_CHESS) continue;
                if ((u->match_uid != 0u && mu->uid == u->match_uid) ||
                    (u->match_uid == 0u && mu->r == u->home_r && mu->c == u->home_c)) {
                    board_mu = mu;
                    break;
                }
            }
            if (board_mu && board_mu->star >= 2) {
                golden = true;
                if (dch && !dch->is_golden && dch->golden_id[0] != '\0' && lm->data_store) {
                    int32_t gci = sh_data_find_chess(lm->data_store, dch->golden_id);
                    if (gci >= 0) dch = &lm->data_store->chess[gci];
                }
            }
        }

        if (dch) {
            def_str = dch->chess_id[0] ? dch->chess_id : (def ? def->id_str : NULL);
            char_id_str = dch->char_id[0] ? dch->char_id : NULL;
            name_str = dch->name[0] ? dch->name : def_str;
            spine_str = char_id_str ? char_id_str : def_str;
            avatar_str = char_id_str ? char_id_str : def_str;
            golden = golden || dch->is_golden;
            tier = dch->tier > 0 ? dch->tier : (def && def->tier > 0 ? (int32_t)def->tier : 1);
        } else if (def && def->id_str[0] != '\0') {
            def_str = def->id_str;
            name_str = def->id_str;
            spine_str = def->id_str;
            avatar_str = def->id_str;
            tier = def->tier > 0 ? (int32_t)def->tier : 1;
        } else {
            ShJsonBuf tmp;
            jbuf_init(&tmp, id_tmp, sizeof(id_tmp));
            JBUF_LIT(&tmp, "chess_");
            jbuf_i64(&tmp, u->def_id);
            jbuf_finish(&tmp);
            def_str = id_tmp;
            name_str = id_tmp;
            spine_str = id_tmp;
            avatar_str = id_tmp;
            tier = 1;
        }
    }

    if (tier < 1) tier = 1;
    double max_hp = u->has_stats ? u->s.max_hp : u->hp;
    if (max_hp < 1.0) max_hp = 1.0;
    double interval = u->has_stats ? u->s.interval : 1.0;
    if (!(interval > 0.0)) interval = 1.0;

    JBUF_LIT(jb, "{\"id\":");
    jbuf_i64(jb, u->id);
    JBUF_LIT(jb, ",\"kind\":");
    jbuf_str(jb, kind_s);
    JBUF_LIT(jb, ",\"side\":");
    jbuf_str(jb, side_s);
    JBUF_LIT(jb, ",\"ownerId\":");
    if (u->side == SH_SIDE_ALLY && seat >= 0 && seat < lm->match.num_players) {
        jbuf_str(jb, lm->player_ids[seat]);
    } else {
        JBUF_LIT(jb, "null");
    }
    JBUF_LIT(jb, ",\"defId\":");
    jbuf_str(jb, def_str);
    if (char_id_str) {
        JBUF_LIT(jb, ",\"charId\":");
        jbuf_str(jb, char_id_str);
        char skin_buf[64];
        if (u->side == SH_SIDE_ALLY &&
            lm_seat_skin_for(lm, seat, char_id_str, skin_buf, sizeof(skin_buf))) {
            JBUF_LIT(jb, ",\"skinId\":");
            jbuf_str(jb, skin_buf);
        }
    }
    JBUF_LIT(jb, ",\"name\":");
    jbuf_str(jb, name_str);
    JBUF_LIT(jb, ",\"tier\":");
    jbuf_i64(jb, tier);
    JBUF_LIT(jb, ",\"golden\":");
    jbuf_bool(jb, golden);
    if (u->side == SH_SIDE_ALLY && u->skill_index >= 0) {
        JBUF_LIT(jb, ",\"skillIndex\":");
        jbuf_i64(jb, u->skill_index);
    }
    JBUF_LIT(jb, ",\"atkInterval\":");
    jbuf_f3(jb, interval);
    JBUF_LIT(jb, ",\"spine\":");
    jbuf_str(jb, spine_str);
    JBUF_LIT(jb, ",\"avatar\":");
    jbuf_str(jb, avatar_str);
    JBUF_LIT(jb, ",\"x\":");
    jbuf_f3(jb, u->x);
    JBUF_LIT(jb, ",\"y\":");
    jbuf_f3(jb, u->y);
    JBUF_LIT(jb, ",\"facing\":");
    jbuf_i64(jb, facing);
    JBUF_LIT(jb, ",\"dir\":");
    jbuf_str(jb, dir_s);
    JBUF_LIT(jb, ",\"maxHp\":");
    jbuf_i64(jb, lm_round_i64(max_hp));
    if (u->motion == SH_MOTION_FLY) {
        JBUF_LIT(jb, ",\"motion\":\"FLY\"");
    }
    if (u->side == SH_SIDE_ENEMY) {
        JBUF_LIT(jb, ",\"elite\":");
        jbuf_bool(jb, elite);
    }
    if (is_boss) {
        JBUF_LIT(jb, ",\"boss\":true");
    }
    if (board_mu) {
        JBUF_LIT(jb, ",\"uid\":");
        jbuf_u64(jb, board_mu->uid);
        if (board_mu->item_count > 0) {
            JBUF_LIT(jb, ",\"items\":[");
            for (int32_t k = 0; k < board_mu->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
                if (k > 0) jbuf_char(jb, ',');
                char itmp[32];
                jbuf_str(jb, resolve_item_id_str(lm, board_mu->items[k], itmp));
            }
            jbuf_char(jb, ']');
        }
    }
    if (u->hidden && u->alive && u->deployed) {
        JBUF_LIT(jb, ",\"hidden\":true");
    }
    jbuf_char(jb, '}');
}

static void emit_battle_unit_stats_entry_json(ShJsonBuf *jb, const ShLiveMatch *lm,
                                              const ShBattle *b, int32_t owner_seat,
                                              const ShUnit *u) {
    char id_tmp[32];
    const char *def_str = NULL;
    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    if (u->side == SH_SIDE_ENEMY) {
        const ShEnemyDef *ed = (lm->data_store && u->def_id >= 0 &&
                                u->def_id < lm->data_store->enemy_count)
                                   ? &lm->data_store->enemies[u->def_id]
                                   : NULL;
        if (ed && ed->key[0] != '\0') def_str = ed->key;
        else { snprintf(id_tmp, sizeof(id_tmp), "enemy_%d", (int)u->def_id); def_str = id_tmp; }
    } else {
        const ShUnitDefEntry *def = (lm->gd && u->def_id >= 0) ? sh_gd_get_unit(lm->gd, u->def_id) : NULL;
        if (def && def->id_str[0] != '\0') def_str = def->id_str;
        else { snprintf(id_tmp, sizeof(id_tmp), "chess_%d", (int)u->def_id); def_str = id_tmp; }
    }
    (void)owner_seat;

    double base_hp   = ub ? ub->max_hp : (u->has_stats ? u->s.max_hp : u->hp);
    double base_atk  = ub ? ub->atk : (u->has_stats ? u->s.atk : 0.0);
    double base_def  = ub ? ub->def : (u->has_stats ? u->s.def : 0.0);
    double base_res  = ub ? ub->res : (u->has_stats ? u->s.res : 0.0);
    double base_aspd = (ub && ub->aspd > 0.0) ? ub->aspd : 100.0;
    double base_bat  = (ub && ub->bat > 0.0) ? ub->bat : 1.0;
    double base_iv   = floor((base_bat * 100.0 / base_aspd) * 100.0 + 0.5) / 100.0;
    double base_blk  = ub ? ub->block_cnt : 0.0;
    double base_ms   = ub ? ub->move_speed : 0.0;
    double base_rt   = (u->side != SH_SIDE_ENEMY && ub) ? ub->respawn_time : 0.0;

    double cur_hp  = u->has_stats && u->s.max_hp > 0.0 ? u->s.max_hp : base_hp;
    double cur_atk = u->has_stats ? u->s.atk : base_atk;
    double cur_def = u->has_stats ? u->s.def : base_def;
    double cur_res = u->has_stats ? u->s.res : base_res;
    double cur_iv  = (u->has_stats && u->s.interval > 0.0)
                         ? floor(u->s.interval * 100.0 + 0.5) / 100.0
                         : base_iv;
    int32_t cur_blk = u->has_stats ? (u->s.block_cnt >= 0 ? u->s.block_cnt : 0)
                                   : (int32_t)lm_round_i64(base_blk);
    double cur_ms  = u->has_stats ? u->s.move_speed : base_ms;
    bool silenced  = u->has_stats && ((u->s.flags & SH_FLAG_SILENCE) != 0u);

    JBUF_LIT(jb, "{\"id\":");
    jbuf_i64(jb, u->id);
    JBUF_LIT(jb, ",\"uid\":");
    if (u->match_uid != 0u) jbuf_u64(jb, u->match_uid);
    else JBUF_LIT(jb, "null");
    JBUF_LIT(jb, ",\"defId\":");
    jbuf_str(jb, def_str);
    JBUF_LIT(jb, ",\"hp\":");
    jbuf_i64(jb, u->hp > 0.0 ? lm_round_i64(u->hp) : 0);
    JBUF_LIT(jb, ",\"alive\":");
    jbuf_bool(jb, u->alive);
    JBUF_LIT(jb, ",\"maxHp\":");
    jbuf_i64(jb, lm_round_i64(cur_hp));
    JBUF_LIT(jb, ",\"atk\":");
    jbuf_i64(jb, lm_round_i64(cur_atk));
    JBUF_LIT(jb, ",\"def\":");
    jbuf_i64(jb, lm_round_i64(cur_def));
    JBUF_LIT(jb, ",\"res\":");
    jbuf_f3(jb, floor(cur_res * 10.0 + 0.5) / 10.0);
    JBUF_LIT(jb, ",\"interval\":");
    jbuf_f3(jb, cur_iv);
    JBUF_LIT(jb, ",\"blockCnt\":");
    jbuf_i64(jb, cur_blk < 0 ? 0 : cur_blk);
    JBUF_LIT(jb, ",\"moveSpeed\":");
    jbuf_f3(jb, floor(cur_ms * 100.0 + 0.5) / 100.0);
    if (base_rt > 0.0) {
        double rmul = ((u->has_stats && u->s.redeploy_mul > 0.0) ? u->s.redeploy_mul : 1.0) *
                      ((u->persist_redeploy_mul > 0.0) ? u->persist_redeploy_mul : 1.0);
        JBUF_LIT(jb, ",\"respawnTime\":");
        jbuf_f3(jb, floor(base_rt * rmul * 10.0 + 0.5) / 10.0);
    }
    JBUF_LIT(jb, ",\"base\":{\"maxHp\":");
    jbuf_i64(jb, lm_round_i64(base_hp));
    JBUF_LIT(jb, ",\"atk\":");
    jbuf_i64(jb, lm_round_i64(base_atk));
    JBUF_LIT(jb, ",\"def\":");
    jbuf_i64(jb, lm_round_i64(base_def));
    JBUF_LIT(jb, ",\"res\":");
    jbuf_f3(jb, floor(base_res * 10.0 + 0.5) / 10.0);
    JBUF_LIT(jb, ",\"interval\":");
    jbuf_f3(jb, base_iv);
    JBUF_LIT(jb, ",\"blockCnt\":");
    jbuf_i64(jb, lm_round_i64(base_blk) < 0 ? 0 : lm_round_i64(base_blk));
    JBUF_LIT(jb, ",\"moveSpeed\":");
    jbuf_f3(jb, floor(base_ms * 100.0 + 0.5) / 100.0);
    if (base_rt > 0.0) {
        JBUF_LIT(jb, ",\"respawnTime\":");
        jbuf_f3(jb, floor(base_rt * 10.0 + 0.5) / 10.0);
    }
    JBUF_LIT(jb, "}");
    if (u->side != SH_SIDE_ENEMY && u->ally_idx >= 0 && b->ally_ranges &&
        b->ally_ranges[u->ally_idx].rel_range_count > 0) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        JBUF_LIT(jb, ",\"range\":[");
        int32_t rc = ar->rel_range_count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : ar->rel_range_count;
        for (int32_t k = 0; k < rc; k++) {
            if (k > 0) jbuf_char(jb, ',');
            jbuf_char(jb, '[');
            jbuf_i64(jb, ar->rel_range_rc[k * 2]);
            jbuf_char(jb, ',');
            jbuf_i64(jb, ar->rel_range_rc[k * 2 + 1]);
            jbuf_char(jb, ']');
        }
        jbuf_char(jb, ']');
    }
    JBUF_LIT(jb, ",\"dir\":");
    jbuf_str(jb, dir_name(u->dir));
    JBUF_LIT(jb, ",\"silenced\":");
    jbuf_bool(jb, silenced);
    jbuf_char(jb, '}');
}

size_t sh_live_match_emit_field_json(const ShLiveMatch *lm, int32_t seat,
                                     char *buf, size_t cap) {
    if (!lm || !seat_valid(lm, seat)) return 0u;
    const ShBattle *b = lm_battle_of_seat(lm, seat);
    bool is_boss = (lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active;
    ShBattleKind bkind = b ? b->cfg.kind
                           : (lm->phase == SH_PHASE_UNITE ? SH_BATTLE_UNITE
                                                          : (lm->hidden_core_active ? SH_BATTLE_HIDDEN
                                                                                    : (is_boss ? SH_BATTLE_BOSS : SH_BATTLE_NORMAL)));
    const char *kind_str = (bkind == SH_BATTLE_HIDDEN) ? "hidden"
                         : (bkind == SH_BATTLE_BOSS)   ? "boss"
                         : (bkind == SH_BATTLE_UNITE)  ? "unite"
                                                       : "normal";
    char fid[64];
    format_seat_field_id(fid, lm, seat);

    int32_t partner = (is_boss && lm->phase != SH_PHASE_UNITE) ? lm->seat_boss_partner[seat] : -1;
    int32_t p0 = seat;
    int32_t p1 = -1;
    if (partner >= 0 && seat_valid(lm, partner) && lm_battle_of_seat(lm, partner) == b) {
        int32_t pi = lm->seat_boss_pair_idx[seat];
        if (pi >= 0 && pi < lm->boss_pair_count) {
            p0 = lm->boss_pairs[pi][0];
            p1 = lm->boss_pairs[pi][1];
        }
    }

    ShJsonBuf jb;
    jbuf_init(&jb, buf, cap);

    JBUF_LIT(&jb, "{\"t\":\"m.field\",\"fieldId\":");
    jbuf_str(&jb, fid);
    JBUF_LIT(&jb, ",\"kind\":");
    jbuf_str(&jb, kind_str);
    JBUF_LIT(&jb, ",\"live\":true,\"rect\":");
    emit_battle_rect_json(&jb, bkind);
    JBUF_LIT(&jb, ",\"stageId\":");
    jbuf_str(&jb, lm->stage_id);
    JBUF_LIT(&jb, ",\"players\":[");
    if (bkind == SH_BATTLE_UNITE) {
        bool fp = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->unite_helper_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fp) jbuf_char(&jb, ',');
            fp = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        if (fp) jbuf_str(&jb, lm->player_ids[seat]);
    } else {
        jbuf_str(&jb, lm->player_ids[p0]);
        if (p1 >= 0 && seat_valid(lm, p1)) {
            jbuf_char(&jb, ',');
            jbuf_str(&jb, lm->player_ids[p1]);
        }
    }
    JBUF_LIT(&jb, "],\"sides\":{");
    if (bkind == SH_BATTLE_UNITE) {
        bool fp = true;
        int32_t hi = 0;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->unite_helper_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            if (!fp) jbuf_char(&jb, ',');
            fp = false;
            jbuf_str(&jb, lm->player_ids[s]);
            JBUF_LIT(&jb, hi == 0 ? ":\"L\"" : ":\"R\"");
            hi++;
        }
        if (fp) { jbuf_str(&jb, lm->player_ids[seat]); JBUF_LIT(&jb, ":\"L\""); }
    } else {
        jbuf_str(&jb, lm->player_ids[p0]);
        JBUF_LIT(&jb, ":\"L\"");
        if (p1 >= 0 && seat_valid(lm, p1)) {
            jbuf_char(&jb, ',');
            jbuf_str(&jb, lm->player_ids[p1]);
            JBUF_LIT(&jb, ":\"R\"");
        }
    }
    JBUF_LIT(&jb, "},\"units\":[");

    if (b) {
        bool first = true;
        for (int32_t i = 0; i < b->unit_count; i++) {
            const ShUnit *u = &b->units[i];
            bool is_down = (u->has_body && !u->alive && u->respawn_at < 1e300);
            if (!(u->alive && u->deployed) && !is_down) continue;
            int32_t useat = seat;
            if (u->side == SH_SIDE_ALLY && u->player_idx >= 0 && u->player_idx < b->player_count) {
                uint32_t opid = (uint32_t)b->players[u->player_idx].id;
                for (int32_t ms = 0; ms < lm->match.num_players; ms++) {
                    if (lm->match.players[ms].player_id == opid) { useat = ms; break; }
                }
            }
            if (!first) jbuf_char(&jb, ',');
            first = false;
            emit_battle_unit_info_json(&jb, lm, b, useat, u);
        }
    }
    JBUF_LIT(&jb, "],\"unitStats\":[");
    if (b) {
        bool first_st = true;
        for (int32_t i = 0; i < b->unit_count; i++) {
            const ShUnit *u = &b->units[i];
            bool is_down = (u->has_body && !u->alive && u->respawn_at < 1e300);
            if (!(u->alive && u->deployed) && !is_down) continue;
            if (u->hidden && u->alive && u->deployed) continue;
            if (!first_st) jbuf_char(&jb, ',');
            first_st = false;
            int32_t useat = lm_resolve_unit_owner_seat(lm, b, seat, u);
            emit_battle_unit_stats_entry_json(&jb, lm, b, useat, u);
        }
    }
    JBUF_LIT(&jb, "]}");
    return jbuf_finish(&jb);
}

static void emit_prep_scout_unit_ex(ShJsonBuf *jb, const ShLiveMatch *lm, int32_t seat,
                                    const ShMatchUnit *u, int32_t x, int32_t y,
                                    const char *area, bool include_dir, int32_t dir_override) {
    bool is_item = (u->kind == SH_PIECE_ITEM);
    char id_tmp[32];
    const char *def_id = is_item ? resolve_item_id_str(lm, u->chess_idx, id_tmp)
                                 : resolve_chess_id_str(lm, u->chess_idx, id_tmp);
    const char *name = def_id;
    const char *spine = def_id;
    const char *avatar = def_id;
    const char *char_id = NULL;
    int32_t tier = 1;
    int8_t skill_idx = -1;
    int64_t max_hp = 1000;
    if (lm->data_store) {
        if (is_item) {
            int32_t dii = sh_data_find_item(lm->data_store, def_id);
            if (dii >= 0) {
                if (lm->data_store->items[dii].name[0]) name = lm->data_store->items[dii].name;
                tier = lm->data_store->items[dii].tier > 0 ? lm->data_store->items[dii].tier : 1;
            }
            max_hp = 1;
        } else {
            int32_t dci = sh_data_find_chess(lm->data_store, def_id);
            if (dci >= 0 && u->star >= 2 && !lm->data_store->chess[dci].is_golden &&
                lm->data_store->chess[dci].golden_id[0] != '\0') {
                int32_t gci = sh_data_find_chess(lm->data_store, lm->data_store->chess[dci].golden_id);
                if (gci >= 0) dci = gci;
                def_id = lm->data_store->chess[dci].chess_id;
            }
            if (dci >= 0) {
                if (lm->data_store->chess[dci].name[0]) name = lm->data_store->chess[dci].name;
                if (lm->data_store->chess[dci].char_id[0]) {
                    char_id = lm->data_store->chess[dci].char_id;
                    spine = char_id;
                    avatar = char_id;
                }
                tier = lm->data_store->chess[dci].tier > 0 ? lm->data_store->chess[dci].tier : 1;
                skill_idx = lm->data_store->chess[dci].skill_index;
                lm_seat_loadout_for(lm, seat, lm->data_store->chess[dci].chess_id, char_id,
                                    &skill_idx, NULL, 0u);
                if (lm->data_store->chess[dci].base.max_hp > 0.0) {
                    double cm_hp = 1.1;
                    lm_seat_cult_mul(lm, seat, char_id, NULL, NULL, &cm_hp);
                    max_hp = lm_round_i64(lm->data_store->chess[dci].base.max_hp * cm_hp);
                }
            }
        }
    }
    JBUF_LIT(jb, "{\"id\":");
    jbuf_u64(jb, u->uid);
    JBUF_LIT(jb, ",\"uid\":");
    jbuf_u64(jb, u->uid);
    JBUF_LIT(jb, ",\"kind\":");
    jbuf_str(jb, is_item ? "item" : "op");
    JBUF_LIT(jb, ",\"side\":\"ally\",\"ownerId\":");
    jbuf_str(jb, lm->player_ids[seat]);
    JBUF_LIT(jb, ",\"defId\":");
    jbuf_str(jb, def_id);
    if (!is_item && char_id) {
        JBUF_LIT(jb, ",\"charId\":");
        jbuf_str(jb, char_id);
        char skin_buf[64];
        if (lm_seat_skin_for(lm, seat, char_id, skin_buf, sizeof(skin_buf))) {
            JBUF_LIT(jb, ",\"skinId\":");
            jbuf_str(jb, skin_buf);
        }
    }
    JBUF_LIT(jb, ",\"area\":");
    jbuf_str(jb, area);
    JBUF_LIT(jb, ",\"name\":");
    jbuf_str(jb, name);
    JBUF_LIT(jb, ",\"tier\":");
    jbuf_i64(jb, tier);
    JBUF_LIT(jb, ",\"golden\":");
    jbuf_bool(jb, u->star >= 2);
    if (!is_item && skill_idx >= 0) {
        JBUF_LIT(jb, ",\"skillIndex\":");
        jbuf_i64(jb, skill_idx);
    }
    JBUF_LIT(jb, ",\"spine\":");
    jbuf_str(jb, spine);
    JBUF_LIT(jb, ",\"avatar\":");
    jbuf_str(jb, avatar);
    JBUF_LIT(jb, ",\"x\":");
    jbuf_i64(jb, x);
    JBUF_LIT(jb, ",\"y\":");
    jbuf_i64(jb, y);
    if (include_dir) {
        uint8_t d = (dir_override >= 0) ? (uint8_t)dir_override : u->dir;
        JBUF_LIT(jb, ",\"dir\":");
        jbuf_str(jb, dir_name(d));
        JBUF_LIT(jb, ",\"facing\":");
        jbuf_str(jb, dir_name(d));
    }
    JBUF_LIT(jb, ",\"maxHp\":");
    jbuf_i64(jb, max_hp);
    if (!is_item && u->item_count > 0) {
        JBUF_LIT(jb, ",\"items\":[");
        for (int32_t k = 0; k < u->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
            if (k > 0) jbuf_char(jb, ',');
            char itmp[32];
            jbuf_str(jb, resolve_item_id_str(lm, u->items[k], itmp));
        }
        jbuf_char(jb, ']');
    }
    jbuf_char(jb, '}');
}

size_t sh_live_match_emit_prep_field_json(const ShLiveMatch *lm, int32_t seat,
                                          char *buf, size_t cap) {
    if (!lm || !seat_valid(lm, seat)) return 0u;
    const ShMatchPlayer *p = &lm->match.players[seat];
    ShJsonBuf jb;
    jbuf_init(&jb, buf, cap);

    char fid[SH_LIVE_ID_MAX + 4];
    snprintf(fid, sizeof(fid), "n:%s", lm->player_ids[seat]);

    bool is_boss_prep = (lm->data_store != NULL) &&
                        ((lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active);
    int32_t mate = is_boss_prep ? lm->seat_boss_partner[seat] : -1;
    if (mate >= 0 && !seat_valid(lm, mate)) mate = -1;
    int32_t pidx = lm->seat_boss_pair_idx[seat];
    char my_side = (pidx >= 0 && pidx < lm->boss_pair_count && lm->boss_pairs[pidx][1] == seat) ? 'R' : 'L';
    char mate_side = (my_side == 'L') ? 'R' : 'L';

    JBUF_LIT(&jb, "{\"t\":\"m.field\",\"fieldId\":");
    jbuf_str(&jb, fid);
    if (is_boss_prep) {
        JBUF_LIT(&jb, ",\"kind\":\"boss\",\"rect\":{\"r0\":0,\"r1\":10,\"c0\":0,\"c1\":14},\"side\":");
        jbuf_str(&jb, my_side == 'R' ? "R" : "L");
        if (mate >= 0) {
            JBUF_LIT(&jb, ",\"mate\":{\"playerId\":");
            jbuf_str(&jb, lm->player_ids[mate]);
            JBUF_LIT(&jb, ",\"side\":");
            jbuf_str(&jb, mate_side == 'R' ? "R" : "L");
            jbuf_char(&jb, '}');
        }
    } else {
        JBUF_LIT(&jb, ",\"kind\":\"normal\",\"rect\":{\"r0\":9,\"r1\":12,\"c0\":0,\"c1\":10}");
    }
    JBUF_LIT(&jb, ",\"stageId\":");
    jbuf_str(&jb, lm->stage_id);
    JBUF_LIT(&jb, ",\"players\":[");
    jbuf_str(&jb, lm->player_ids[seat]);
    if (mate >= 0) {
        jbuf_char(&jb, ',');
        jbuf_str(&jb, lm->player_ids[mate]);
    }
    JBUF_LIT(&jb, "],\"prep\":true,\"units\":[");

    bool first = true;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        const ShMatchUnit *u = &p->board[i];
        if (!u->active) continue;
        if (!first) jbuf_char(&jb, ',');
        first = false;
        if (is_boss_prep) {
            ShBossPlacement bp = sh_boss_field_placement(my_side, u->r, u->c, u->dir);
            emit_prep_scout_unit_ex(&jb, lm, seat, u, bp.col, bp.row, "board", true, (int32_t)bp.dir);
        } else {
            emit_prep_scout_unit_ex(&jb, lm, seat, u, u->c, u->r, "board", true, -1);
        }
    }
    if (is_boss_prep && mate >= 0) {
        const ShMatchPlayer *mp = &lm->match.players[mate];
        for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
            const ShMatchUnit *u = &mp->board[i];
            if (!u->active) continue;
            if (!first) jbuf_char(&jb, ',');
            first = false;
            ShBossPlacement bp = sh_boss_field_placement(mate_side, u->r, u->c, u->dir);
            emit_prep_scout_unit_ex(&jb, lm, mate, u, bp.col, bp.row, "board", true, (int32_t)bp.dir);
        }
    }
    for (int32_t i = 0; i < 10 && i < SH_MATCH_HAND_SLOTS; i++) {
        const ShMatchUnit *u = &p->hand[i];
        if (!u->active) continue;
        if (!first) jbuf_char(&jb, ',');
        first = false;
        emit_prep_scout_unit_ex(&jb, lm, seat, u, i, 7, "hand", false, -1);
    }
    for (int32_t i = 0; i < 5 && i < SH_MATCH_BENCH_SLOTS; i++) {
        const ShMatchUnit *u = &p->bench[i];
        if (!u->active) continue;
        if (!first) jbuf_char(&jb, ',');
        first = false;
        emit_prep_scout_unit_ex(&jb, lm, seat, u, 4 + i, 8, "temp", false, -1);
    }
    JBUF_LIT(&jb, "],\"effects\":[");
    {
        bool first_eff = true;
        char bnd_tmp[32];
        const char *bstr = resolve_band_id_str(lm, seat, bnd_tmp);
        if (bstr) {
            const char *eff_id = bstr;
            const char *eff_name = bstr;
            const char *eff_desc = "";
            if (lm->rules_catalog) {
                int32_t bi = sh_rules_find_band(lm->rules_catalog, bstr);
                if (bi >= 0 && bi < lm->rules_catalog->band_count) {
                    const ShBandRuleDef *bd = &lm->rules_catalog->bands[bi];
                    if (bd->effect_id[0]) eff_id = bd->effect_id;
                    if (bd->effect_name[0]) eff_name = bd->effect_name;
                    else if (bd->name[0]) eff_name = bd->name;
                    if (bd->desc[0]) eff_desc = bd->desc;
                }
            }
            JBUF_LIT(&jb, "{\"id\":");
            jbuf_str(&jb, eff_id);
            JBUF_LIT(&jb, ",\"name\":");
            jbuf_str(&jb, eff_name);
            JBUF_LIT(&jb, ",\"desc\":");
            jbuf_str(&jb, eff_desc);
            JBUF_LIT(&jb, ",\"iconKind\":\"band\",\"iconId\":");
            jbuf_str(&jb, bstr);
            jbuf_char(&jb, '}');
            first_eff = false;
        }
        if (lm->rules_rt) {
            const ShRulesSeatState *rst = &lm->rules_rt->seats[seat];
            for (int32_t ei = 0; ei < rst->effect_count && ei < SH_RULES_MAX_EFFECTS; ei++) {
                const ShRuleEffectRef *ef = &rst->effects[ei];
                if (!ef->key[0] && !ef->name[0]) continue;
                if (!first_eff) jbuf_char(&jb, ',');
                first_eff = false;
                JBUF_LIT(&jb, "{\"id\":");
                jbuf_str(&jb, ef->key[0] ? ef->key : ef->name);
                JBUF_LIT(&jb, ",\"name\":");
                jbuf_str(&jb, ef->name[0] ? ef->name : ef->key);
                JBUF_LIT(&jb, ",\"desc\":");
                jbuf_str(&jb, ef->name[0] ? ef->name : ef->key);
                JBUF_LIT(&jb, ",\"iconKind\":\"choice\",\"iconId\":");
                jbuf_str(&jb, ef->key[0] ? ef->key : "choice");
                if (ef->counter > 0) {
                    JBUF_LIT(&jb, ",\"counter\":");
                    jbuf_i64(&jb, ef->counter);
                }
                jbuf_char(&jb, '}');
            }
            for (int32_t bi = 0; bi < rst->bounty_count && bi < SH_RULES_MAX_BOUNTIES; bi++) {
                const ShActiveBounty *bt = &rst->bounties[bi];
                if (!first_eff) jbuf_char(&jb, ',');
                first_eff = false;
                JBUF_LIT(&jb, "{\"id\":");
                jbuf_str(&jb, bt->card.id[0] ? bt->card.id : "bounty");
                JBUF_LIT(&jb, ",\"name\":");
                jbuf_str(&jb, bt->card.name[0] ? bt->card.name : "悬赏");
                JBUF_LIT(&jb, ",\"desc\":");
                jbuf_str(&jb, bt->card.desc[0] ? bt->card.desc : bt->card.desc_raw);
                JBUF_LIT(&jb, ",\"iconKind\":\"choice\",\"iconId\":");
                jbuf_str(&jb, bt->card.id[0] ? bt->card.id : "bounty");
                if (bt->rounds_left < 90) {
                    JBUF_LIT(&jb, ",\"counter\":");
                    jbuf_i64(&jb, bt->rounds_left);
                }
                jbuf_char(&jb, '}');
            }
        }
    }
    JBUF_LIT(&jb, "],\"nextEnemies\":");
    emit_next_enemies_array(&jb, lm, seat);
    jbuf_char(&jb, '}');
    return jbuf_finish(&jb);
}

typedef struct LmResultTitleDef {
    const char *id;
    const char *pic_id;
    const char *name;
    const char *text;
    bool        only_on_win;
    bool        is_min;
} LmResultTitleDef;

static const LmResultTitleDef kOfficialTitles[6] = {
    { "comment_1", "comment_icon_1", "卫戍之星", "对敌方领袖造成伤害最高（仅胜利时）", true,  false },
    { "comment_2", "comment_icon_2", "不朽盟约", "激活的盟约层数总和最高",             false, false },
    { "comment_3", "comment_icon_3", "坚若磐石", "目标生命值损失最少",                   false, true  },
    { "comment_4", "comment_icon_4", "精英云集", "晋升精锐次数最多",                     false, false },
    { "comment_5", "comment_icon_5", "万事俱备", "装备配发数量最多",                     false, false },
    { "comment_6", "comment_icon_6", "挥金如土", "消耗资金最多",                         false, false },
};

static int32_t lm_seat_activated_layers(const ShLiveMatch *lm, int32_t s) {
    int32_t act_layers = 0;
    if (lm->rules_rt && lm->rules_catalog && seat_valid(lm, s)) {
        for (int32_t bi = 0; bi < lm->rules_catalog->bond_count && bi < SH_RULES_MAX_BONDS; bi++) {
            if (lm->rules_rt->seats[s].bond_active_mask & (UINT32_C(1) << (uint32_t)bi)) {
                act_layers += lm->rules_rt->seats[s].layers[bi];
            }
        }
    }
    return act_layers;
}

static void lm_assign_result_titles(const ShLiveMatch *lm, int32_t out_title_idx[SH_MAX_PLAYER_CAPACITY]) {
    for (int32_t s = 0; s < SH_MAX_PLAYER_CAPACITY; s++) out_title_idx[s] = -1;
    if (!lm || lm->is_test) return;
    int32_t np = lm->match.num_players;
    if (np <= 0 || np > SH_MAX_PLAYER_CAPACITY) return;

    typedef struct TitleCand {
        int32_t seat;
        int32_t ti;
        int32_t rank;
        double  rel;
    } TitleCand;
    TitleCand cands[6 * SH_MAX_PLAYER_CAPACITY];
    int32_t ncand = 0;

    for (int32_t ti = 0; ti < 6; ti++) {
        if (kOfficialTitles[ti].only_on_win && !lm->victory) continue;
        double vals[SH_MAX_PLAYER_CAPACITY];
        bool elig[SH_MAX_PLAYER_CAPACITY];
        int32_t elig_cnt = 0;
        double best = kOfficialTitles[ti].is_min ? 1e18 : 0.0;

        for (int32_t s = 0; s < np; s++) {
            const ShMatchPlayer *p = &lm->match.players[s];
            const ShLiveSeat *ls = &lm->seats[s];
            if (ls->ai_takeover_round > 0) {
                vals[s] = 0.0;
                elig[s] = false;
                continue;
            }
            bool alive = (!p->eliminated && !ls->left);
            double v = 0.0;
            switch (ti) {
                case 0: v = ls->total_boss_dmg; break;
                case 1: v = (double)lm_seat_activated_layers(lm, s); break;
                case 2: v = (double)(ls->lp_lost > 0 ? ls->lp_lost : 0); break;
                case 3: v = (double)ls->merges; break;
                case 4: v = (double)ls->items_equipped; break;
                case 5: v = (double)ls->gold_spent; break;
                default: break;
            }
            vals[s] = v;
            if (kOfficialTitles[ti].is_min) {
                elig[s] = alive;
                if (alive) {
                    if (v < best) best = v;
                    elig_cnt++;
                }
            } else {
                elig[s] = (v > 0.0);
                if (v > best) best = v;
                if (v > 0.0) elig_cnt++;
            }
        }
        if (elig_cnt == 0 || (!kOfficialTitles[ti].is_min && best <= 0.0)) continue;

        for (int32_t s = 0; s < np; s++) {
            if (!elig[s]) continue;
            int32_t rank = 0;
            for (int32_t o = 0; o < np; o++) {
                if (!elig[o]) continue;
                if (kOfficialTitles[ti].is_min) {
                    if (vals[o] < vals[s]) rank++;
                } else {
                    if (vals[o] > vals[s]) rank++;
                }
            }
            double rel = kOfficialTitles[ti].is_min ? ((best + 1.0) / (vals[s] + 1.0)) : (vals[s] / best);
            cands[ncand++] = (TitleCand){ s, ti, rank, rel };
        }
    }

    /* Sort by rank asc, rel desc, ti asc, seat asc */
    for (int32_t i = 0; i < ncand; i++) {
        for (int32_t j = i + 1; j < ncand; j++) {
            bool swap = false;
            if (cands[j].rank != cands[i].rank) swap = cands[j].rank < cands[i].rank;
            else if (cands[j].rel != cands[i].rel) swap = cands[j].rel > cands[i].rel;
            else if (cands[j].ti != cands[i].ti) swap = cands[j].ti < cands[i].ti;
            else swap = cands[j].seat < cands[i].seat;
            if (swap) { TitleCand tmp = cands[i]; cands[i] = cands[j]; cands[j] = tmp; }
        }
    }

    uint32_t used_titles = 0u;
    for (int32_t i = 0; i < ncand; i++) {
        int32_t s = cands[i].seat;
        int32_t ti = cands[i].ti;
        if (out_title_idx[s] >= 0) continue;
        if (used_titles & (UINT32_C(1) << (uint32_t)ti)) continue;
        out_title_idx[s] = ti;
        used_titles |= (UINT32_C(1) << (uint32_t)ti);
    }
}

static int32_t lm_trophies_for(const ShLiveMatch *lm, int32_t rounds_passed, bool hidden_cleared) {
    if (!lm || lm->is_test || lm->match.num_players <= 1) return 0;
    int32_t diff = parse_difficulty_idx(lm->difficulty);
    if (diff < 0 || diff > 3) diff = 1;
    static const int32_t kTrophyTbl[5][4] = {
        { 0, 0, 0, 0 }, /* <= 4 */
        { 1, 1, 1, 1 }, /* <= 8 */
        { 2, 2, 2, 2 }, /* <= 11 */
        { 2, 3, 3, 3 }, /* <= 13 */
        { 3, 4, 5, 6 }, /* >= 14 */
    };
    int32_t row = (rounds_passed <= 4) ? 0 : (rounds_passed <= 8) ? 1 : (rounds_passed <= 11) ? 2 : (rounds_passed <= 13) ? 3 : 4;
    int32_t n = kTrophyTbl[row][diff];
    if (hidden_cleared && diff >= 1) {
        static const int32_t kHiddenTrophy[4] = { 0, 5, 7, 8 };
        n = kHiddenTrophy[diff];
    }
    return n;
}

static int32_t lm_reward_for(const ShLiveMatch *lm, int32_t rounds_passed) {
    if (!lm || lm->is_test || rounds_passed <= 0) return 0;
    static const int32_t kBase[15] = { 0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 120, 140, 160, 200 };
    int32_t r = rounds_passed > 14 ? 14 : rounds_passed;
    int32_t diff = parse_difficulty_idx(lm->difficulty);
    static const double kDiffMul[4] = { 1.0, 1.6, 1.7, 1.7 };
    double df = (diff >= 0 && diff <= 3) ? kDiffMul[diff] : 1.0;
    double mode_mul = (lm->match.num_players <= 1) ? 1.0 : 1.25;
    return (int32_t)lm_round_i64((double)kBase[r] * df * mode_mul);
}

static void lm_record_final_damage(ShLiveMatch *lm, int32_t seat, const ShBattle *b, bool is_hidden) {
    if (!lm || !b || !seat_valid(lm, seat)) return;
    ShFinalSeatDmg *dst = is_hidden ? &lm->final_dmg_hidden[seat] : &lm->final_dmg_boss[seat];
    memset(dst, 0, sizeof(*dst));
    dst->valid = true;
    dst->round = lm->round;
    dst->seconds = b->time > 0.1 ? b->time : 0.1;
    uint32_t want_pid = lm->match.players[seat].player_id;

    for (int32_t i = 0; i < b->unit_count; i++) {
        const ShUnit *u = &b->units[i];
        if (u->side != SH_SIDE_ALLY) continue;
        if (u->player_idx >= 0 && u->player_idx < b->player_count &&
            (uint32_t)b->players[u->player_idx].id != want_pid) {
            continue;
        }
        double d = u->stat_dmg > 0.0 ? u->stat_dmg : 0.0;
        double h = u->stat_heal > 0.0 ? u->stat_heal : 0.0;
        if (d <= 0.0 && h <= 0.0) continue;
        dst->total_dmg += d;
        dst->total_heal += h;

        const ShUnitDefEntry *def = (lm->gd && u->def_id >= 0) ? sh_gd_get_unit(lm->gd, u->def_id) : NULL;
        if (u->kind == SH_KIND_OP && def && def->id_str[0] != '\0') {
            int32_t found = -1;
            for (int32_t k = 0; k < dst->op_count; k++) {
                if (strcmp(dst->ops[k].def_id, def->id_str) == 0) { found = k; break; }
            }
            if (found >= 0) {
                dst->ops[found].damage += d;
                dst->ops[found].healing += h;
            } else if (dst->op_count < 16) {
                ShFinalOpDmg *op = &dst->ops[dst->op_count++];
                copy_str_bounded(op->def_id, sizeof(op->def_id), def->id_str);
                op->damage = d;
                op->healing = h;
            }
        } else {
            dst->other_dmg += d;
            dst->other_heal += h;
        }
    }
    /* Sort ops descending by damage, then healing */
    for (int32_t i = 0; i < dst->op_count; i++) {
        for (int32_t j = i + 1; j < dst->op_count; j++) {
            if (dst->ops[j].damage > dst->ops[i].damage ||
                (dst->ops[j].damage == dst->ops[i].damage && dst->ops[j].healing > dst->ops[i].healing)) {
                ShFinalOpDmg tmp = dst->ops[i];
                dst->ops[i] = dst->ops[j];
                dst->ops[j] = tmp;
            }
        }
    }
    if (dst->op_count > 12) dst->op_count = 12;
}

static void emit_final_dmg_entry_json(ShJsonBuf *jb, const char *kind, const ShFinalSeatDmg *d) {
    JBUF_LIT(jb, "{\"kind\":");
    jbuf_str(jb, kind);
    JBUF_LIT(jb, ",\"round\":");
    jbuf_i64(jb, d->round);
    JBUF_LIT(jb, ",\"seconds\":");
    jbuf_f3(jb, floor(d->seconds * 10.0 + 0.5) / 10.0);
    JBUF_LIT(jb, ",\"total\":");
    jbuf_i64(jb, lm_round_i64(d->total_dmg));
    if (d->total_heal >= 1.0) {
        JBUF_LIT(jb, ",\"healing\":");
        jbuf_i64(jb, lm_round_i64(d->total_heal));
    }
    if (d->other_dmg >= 1.0) {
        JBUF_LIT(jb, ",\"otherDamage\":");
        jbuf_i64(jb, lm_round_i64(d->other_dmg));
    }
    if (d->other_heal >= 1.0) {
        JBUF_LIT(jb, ",\"otherHealing\":");
        jbuf_i64(jb, lm_round_i64(d->other_heal));
    }
    JBUF_LIT(jb, ",\"ops\":[");
    for (int32_t k = 0; k < d->op_count; k++) {
        if (k > 0) jbuf_char(jb, ',');
        JBUF_LIT(jb, "{\"id\":");
        jbuf_str(jb, d->ops[k].def_id);
        JBUF_LIT(jb, ",\"damage\":");
        jbuf_i64(jb, lm_round_i64(d->ops[k].damage));
        if (d->ops[k].healing >= 1.0) {
            JBUF_LIT(jb, ",\"healing\":");
            jbuf_i64(jb, lm_round_i64(d->ops[k].healing));
        }
        jbuf_char(jb, '}');
    }
    JBUF_LIT(jb, "]}");
}

size_t sh_live_match_emit_result_json_for_seat(const ShLiveMatch *lm, int32_t seat,
                                               const char *recipient_pid,
                                               char *buf, size_t cap) {
    (void)seat;
    if (!lm) return 0u;
    ShJsonBuf jb;
    jbuf_init(&jb, buf, cap);
    int32_t assigned_titles[SH_MAX_PLAYER_CAPACITY];
    lm_assign_result_titles(lm, assigned_titles);

    char mid_str[32];
    format_match_id_str(mid_str, lm->match.match_id);
    int64_t duration_ms = lm->last_tick_ms - lm->match_started_ms;
    if (duration_ms < 0) duration_ms = 0;

    JBUF_LIT(&jb, "{\"t\":\"m.result\",\"matchId\":");
    jbuf_str(&jb, mid_str);
    if (recipient_pid && recipient_pid[0] != '\0') {
        JBUF_LIT(&jb, ",\"playerId\":");
        jbuf_str(&jb, recipient_pid);
    }
    JBUF_LIT(&jb, ",\"victory\":");
    jbuf_bool(&jb, lm->victory);
    JBUF_LIT(&jb, ",\"roundsPassed\":");
    jbuf_i64(&jb, lm->rounds_passed);
    JBUF_LIT(&jb, ",\"lastRound\":");
    jbuf_i64(&jb, lm->max_rounds);
    JBUF_LIT(&jb, ",\"maxRounds\":");
    jbuf_i64(&jb, lm->max_rounds);
    JBUF_LIT(&jb, ",\"hiddenReached\":");
    jbuf_bool(&jb, lm->hidden_core_unlocked);
    JBUF_LIT(&jb, ",\"hiddenCleared\":");
    jbuf_bool(&jb, lm->hidden_core_cleared);
    JBUF_LIT(&jb, ",\"reason\":");
    jbuf_str(&jb, lm->end_reason[0] ? lm->end_reason : (lm->victory ? "victory" : "defeat"));
    JBUF_LIT(&jb, ",\"teamLp\":");
    if (lm->boss_round > 0 && lm->round >= lm->boss_round) jbuf_i64(&jb, lm->team_lp);
    else JBUF_LIT(&jb, "null");
    if (lm->is_test) {
        JBUF_LIT(&jb, ",\"test\":true,\"testActions\":");
        jbuf_u64(&jb, lm->test_actions);
    }
    JBUF_LIT(&jb, ",\"sharedBossHp\":");
    jbuf_i64(&jb, lm_round_i64(lm->shared_boss_hp));
    JBUF_LIT(&jb, ",\"modeId\":");
    jbuf_str(&jb, lm->mode_id);
    JBUF_LIT(&jb, ",\"difficulty\":");
    jbuf_str(&jb, lm->difficulty);
    if (lm->version_str[0] != '\0' && strcmp(lm->version_str, "act2autochess") != 0) {
        JBUF_LIT(&jb, ",\"version\":");
        jbuf_str(&jb, lm->version_str);
    }
    if (lm->cs_str[0] != '\0') {
        JBUF_LIT(&jb, ",\"cs\":");
        jbuf_str(&jb, lm->cs_str);
    }
    JBUF_LIT(&jb, ",\"stageId\":");
    jbuf_str(&jb, lm->stage_id);
    JBUF_LIT(&jb, ",\"bossId\":");
    jbuf_str(&jb, lm->boss_id);
    JBUF_LIT(&jb, ",\"hiddenBossId\":");
    if (lm->hidden_boss_id[0] != '\0') jbuf_str(&jb, lm->hidden_boss_id);
    else JBUF_LIT(&jb, "null");
    JBUF_LIT(&jb, ",\"seed\":");
    jbuf_u64(&jb, lm->match_seed);
    JBUF_LIT(&jb, ",\"durationMs\":");
    jbuf_i64(&jb, duration_ms);

    JBUF_LIT(&jb, ",\"players\":[");
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (s > 0) jbuf_char(&jb, ',');
        const ShMatchPlayer *p = &lm->match.players[s];
        const ShLiveSeat *ls = &lm->seats[s];
        const ShMatchCatalog *cat = lm->match.catalog;
        bool alive = (!p->eliminated && !ls->left);
        int32_t p_rounds = (!alive && ls->eliminated_round > 0)
                               ? (ls->eliminated_round - 1)
                               : lm->rounds_passed;
        if (p_rounds < 0) p_rounds = 0;
        char bnd_tmp[32];
        const char *band_str = resolve_band_id_str(lm, s, bnd_tmp);

        JBUF_LIT(&jb, "{\"playerId\":");
        jbuf_str(&jb, lm->player_ids[s]);
        JBUF_LIT(&jb, ",\"id\":");
        jbuf_u64(&jb, p->player_id);
        JBUF_LIT(&jb, ",\"seat\":");
        jbuf_i64(&jb, s);
        JBUF_LIT(&jb, ",\"name\":");
        jbuf_str(&jb, lm->player_names[s]);
        JBUF_LIT(&jb, ",\"isBot\":");
        jbuf_bool(&jb, p->is_bot != 0);
        JBUF_LIT(&jb, ",\"left\":");
        jbuf_bool(&jb, ls->left);
        JBUF_LIT(&jb, ",\"alive\":");
        jbuf_bool(&jb, alive);
        JBUF_LIT(&jb, ",\"eliminated\":");
        jbuf_bool(&jb, !alive);
        JBUF_LIT(&jb, ",\"victory\":");
        jbuf_bool(&jb, lm->victory && alive);
        JBUF_LIT(&jb, ",\"roundsPassed\":");
        jbuf_i64(&jb, p_rounds);
        JBUF_LIT(&jb, ",\"creditedKills\":");
        jbuf_i64(&jb, ls->total_kills);
        JBUF_LIT(&jb, ",\"eliminatedRound\":");
        if (!alive && ls->eliminated_round > 0) jbuf_i64(&jb, ls->eliminated_round);
        else JBUF_LIT(&jb, "null");
        JBUF_LIT(&jb, ",\"lp\":");
        jbuf_i64(&jb, p->hp > 0 ? p->hp : 0);
        JBUF_LIT(&jb, ",\"hp\":");
        jbuf_i64(&jb, p->hp);
        JBUF_LIT(&jb, ",\"level\":");
        jbuf_i64(&jb, p->level);
        JBUF_LIT(&jb, ",\"bandId\":");
        if (band_str) jbuf_str(&jb, band_str);
        else JBUF_LIT(&jb, "null");

        /* lineup */
        JBUF_LIT(&jb, ",\"lineup\":[");
        bool first_u = true;
        for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
            const ShMatchUnit *u = &p->board[i];
            if (!u->active || u->kind != SH_PIECE_CHESS) continue;
            if (!first_u) jbuf_char(&jb, ',');
            first_u = false;
            char cid_tmp[32];
            const char *cid_str = resolve_chess_id_str(lm, u->chess_idx, cid_tmp);
            const char *char_id_str = NULL;
            if (lm->data_store && cid_str && cid_str[0]) {
                int32_t dci = sh_data_find_chess(lm->data_store, cid_str);
                if (dci >= 0) {
                    if (u->star >= 2 && lm->data_store->chess[dci].golden_id[0] != '\0') {
                        cid_str = lm->data_store->chess[dci].golden_id;
                    }
                    if (lm->data_store->chess[dci].char_id[0] != '\0') {
                        char_id_str = lm->data_store->chess[dci].char_id;
                    }
                }
            }
            int32_t tier = (cat && u->chess_idx >= 0 && u->chess_idx < cat->num_chess)
                               ? (int32_t)cat->chess[u->chess_idx].tier
                               : 1;
            JBUF_LIT(&jb, "{\"id\":");
            jbuf_str(&jb, cid_str);
            if (char_id_str) {
                char skin_buf[64];
                if (lm_seat_skin_for(lm, s, char_id_str, skin_buf, sizeof(skin_buf))) {
                    JBUF_LIT(&jb, ",\"skinId\":");
                    jbuf_str(&jb, skin_buf);
                }
            }
            JBUF_LIT(&jb, ",\"chessIdx\":");
            jbuf_i64(&jb, u->chess_idx);
            JBUF_LIT(&jb, ",\"golden\":");
            jbuf_bool(&jb, u->star >= 2);
            JBUF_LIT(&jb, ",\"tier\":");
            jbuf_i64(&jb, tier);
            JBUF_LIT(&jb, ",\"star\":");
            jbuf_u64(&jb, u->star);
            JBUF_LIT(&jb, ",\"row\":");
            jbuf_i64(&jb, u->r);
            JBUF_LIT(&jb, ",\"col\":");
            jbuf_i64(&jb, u->c);
            JBUF_LIT(&jb, ",\"items\":[");
            for (int32_t k = 0; k < u->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
                if (k > 0) jbuf_char(&jb, ',');
                char itmp[32];
                jbuf_str(&jb, resolve_item_id_str(lm, u->items[k], itmp));
            }
            JBUF_LIT(&jb, "]}");
        }
        JBUF_LIT(&jb, "],\"bonds\":");
        emit_bond_array(&jb, lm, p, false, true);

        JBUF_LIT(&jb, ",\"stats\":{\"dmgDealt\":");
        jbuf_i64(&jb, lm_round_i64(ls->total_dmg_dealt));
        JBUF_LIT(&jb, ",\"kills\":");
        jbuf_i64(&jb, ls->total_kills);
        JBUF_LIT(&jb, ",\"leaks\":");
        jbuf_i64(&jb, ls->total_leaks);
        JBUF_LIT(&jb, ",\"gold\":");
        jbuf_i64(&jb, ls->gold_spent);
        JBUF_LIT(&jb, ",\"refreshes\":");
        jbuf_i64(&jb, ls->refreshes);
        JBUF_LIT(&jb, ",\"merges\":");
        jbuf_i64(&jb, ls->merges);
        JBUF_LIT(&jb, ",\"itemsEquipped\":");
        jbuf_i64(&jb, ls->items_equipped);
        JBUF_LIT(&jb, ",\"bossDamage\":");
        jbuf_i64(&jb, lm_round_i64(ls->total_boss_dmg));
        int32_t act_layers = 0;
        if (lm->rules_rt && lm->rules_catalog) {
            for (int32_t bi = 0; bi < lm->rules_catalog->bond_count && bi < SH_RULES_MAX_BONDS; bi++) {
                if (lm->rules_rt->seats[s].bond_active_mask & (UINT32_C(1) << (uint32_t)bi)) {
                    act_layers += lm->rules_rt->seats[s].layers[bi];
                }
            }
        }
        JBUF_LIT(&jb, ",\"activatedLayers\":");
        jbuf_i64(&jb, act_layers);
        JBUF_LIT(&jb, ",\"lpLost\":");
        jbuf_i64(&jb, ls->lp_lost);
        JBUF_LIT(&jb, ",\"perfectRounds\":");
        jbuf_i64(&jb, ls->perfect_rounds);
        JBUF_LIT(&jb, "}");
        if (lm->final_dmg_boss[s].valid || lm->final_dmg_hidden[s].valid) {
            JBUF_LIT(&jb, ",\"damage\":[");
            bool fd = true;
            if (lm->final_dmg_boss[s].valid) {
                emit_final_dmg_entry_json(&jb, "boss", &lm->final_dmg_boss[s]);
                fd = false;
            }
            if (lm->final_dmg_hidden[s].valid) {
                if (!fd) jbuf_char(&jb, ',');
                emit_final_dmg_entry_json(&jb, "hidden", &lm->final_dmg_hidden[s]);
            }
            jbuf_char(&jb, ']');
        }
        JBUF_LIT(&jb, ",\"title\":");
        if (assigned_titles[s] >= 0 && assigned_titles[s] < 6) {
            const LmResultTitleDef *td = &kOfficialTitles[assigned_titles[s]];
            JBUF_LIT(&jb, "{\"id\":");
            jbuf_str(&jb, td->id);
            JBUF_LIT(&jb, ",\"name\":");
            jbuf_str(&jb, td->name);
            JBUF_LIT(&jb, ",\"picId\":");
            jbuf_str(&jb, td->pic_id);
            JBUF_LIT(&jb, ",\"text\":");
            jbuf_str(&jb, td->text);
            jbuf_char(&jb, '}');
        } else {
            JBUF_LIT(&jb, "null");
        }
        if (ls->ai_takeover_round > 0) {
            JBUF_LIT(&jb, ",\"aiTakeoverRound\":");
            jbuf_i64(&jb, ls->ai_takeover_round);
        }
        JBUF_LIT(&jb, ",\"trophies\":");
        jbuf_i64(&jb, ls->ai_takeover_round > 0 ? 0 : lm_trophies_for(lm, p_rounds, lm->victory && alive && lm->hidden_core_cleared));
        JBUF_LIT(&jb, ",\"reward\":");
        jbuf_i64(&jb, ls->ai_takeover_round > 0 ? 0 : lm_reward_for(lm, p_rounds));
        JBUF_LIT(&jb, ",\"kills\":");
        jbuf_i64(&jb, ls->total_kills);
        JBUF_LIT(&jb, ",\"leaks\":");
        jbuf_i64(&jb, ls->total_leaks);
        JBUF_LIT(&jb, ",\"bossDmg\":");
        jbuf_i64(&jb, lm_round_i64(ls->total_boss_dmg));
        JBUF_LIT(&jb, ",\"roundsWon\":");
        jbuf_i64(&jb, ls->rounds_won);
        JBUF_LIT(&jb, ",\"roundsLost\":");
        jbuf_i64(&jb, ls->rounds_lost);
        jbuf_char(&jb, '}');
    }
    JBUF_LIT(&jb, "]}");

    return jbuf_finish(&jb);
}

size_t sh_live_match_emit_result_json(const ShLiveMatch *lm, char *buf, size_t cap) {
    return sh_live_match_emit_result_json_for_seat(lm, -1, NULL, buf, cap);
}

static void lm_snapshot_seat_out_result(ShLiveMatch *lm, int32_t seat, int64_t now_ms) {
    if (!lm || !seat_valid(lm, seat)) return;
    ShMatchPlayer *p = &lm->match.players[seat];
    ShLiveSeat *ls = &lm->seats[seat];
    if (p->is_bot || ls->left || ls->out_result_json != NULL) return;
    if (lm->phase == SH_PHASE_RESULT || lm->phase == SH_PHASE_ENDED) return;

    int32_t elim_r = ls->eliminated_round > 0 ? ls->eliminated_round : lm->round;
    int32_t r_cap = (lm->boss_round > 0 && elim_r > lm->boss_round) ? lm->boss_round : elim_r;
    int32_t p_rounds = r_cap > 0 ? (r_cap - 1) : 0;
    if (p_rounds < 0) p_rounds = 0;

    char mid_str[32];
    format_match_id_str(mid_str, lm->match.match_id);
    int64_t dur = now_ms - lm->match_started_ms;
    if (dur < 0) dur = 0;
    char bnd_tmp[32];
    const char *band_str = resolve_band_id_str(lm, seat, bnd_tmp);
    const ShMatchCatalog *cat = lm->match.catalog;

    size_t cap = 16384u;
    char *buf = (char *)malloc(cap);
    if (!buf) return;
    ShJsonBuf jb;
    jbuf_init(&jb, buf, cap);

    JBUF_LIT(&jb, "{\"provisional\":true,\"victory\":false,\"roundsPassed\":");
    jbuf_i64(&jb, p_rounds);
    JBUF_LIT(&jb, ",\"hiddenReached\":false,\"hiddenCleared\":false,\"reason\":\"eliminated\",\"modeId\":");
    jbuf_str(&jb, lm->mode_id);
    JBUF_LIT(&jb, ",\"difficulty\":");
    jbuf_str(&jb, lm->difficulty);
    JBUF_LIT(&jb, ",\"stageId\":");
    jbuf_str(&jb, lm->stage_id);
    if (lm->version_str[0] != '\0' && strcmp(lm->version_str, "act2autochess") != 0) {
        JBUF_LIT(&jb, ",\"version\":");
        jbuf_str(&jb, lm->version_str);
    }
    JBUF_LIT(&jb, ",\"bossId\":");
    jbuf_str(&jb, lm->boss_id);
    JBUF_LIT(&jb, ",\"hiddenBossId\":");
    if (lm->hidden_boss_id[0] != '\0') jbuf_str(&jb, lm->hidden_boss_id);
    else JBUF_LIT(&jb, "null");
    JBUF_LIT(&jb, ",\"matchId\":");
    jbuf_str(&jb, mid_str);
    JBUF_LIT(&jb, ",\"durationMs\":");
    jbuf_i64(&jb, dur);
    JBUF_LIT(&jb, ",\"players\":[{\"playerId\":");
    jbuf_str(&jb, lm->player_ids[seat]);
    JBUF_LIT(&jb, ",\"seat\":");
    jbuf_i64(&jb, seat);
    JBUF_LIT(&jb, ",\"name\":");
    jbuf_str(&jb, lm->player_names[seat]);
    JBUF_LIT(&jb, ",\"isBot\":false,\"left\":false,\"alive\":false,\"victory\":false,\"roundsPassed\":");
    jbuf_i64(&jb, p_rounds);
    JBUF_LIT(&jb, ",\"creditedKills\":");
    jbuf_i64(&jb, ls->total_kills);
    JBUF_LIT(&jb, ",\"eliminatedRound\":");
    jbuf_i64(&jb, elim_r);
    JBUF_LIT(&jb, ",\"lp\":0,\"bandId\":");
    if (band_str) jbuf_str(&jb, band_str);
    else JBUF_LIT(&jb, "null");
    JBUF_LIT(&jb, ",\"lineup\":[");
    bool first_u = true;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        const ShMatchUnit *u = &p->board[i];
        if (!u->active || u->kind != SH_PIECE_CHESS) continue;
        if (!first_u) jbuf_char(&jb, ',');
        first_u = false;
        char cid_tmp[32];
        const char *cid_str = resolve_chess_id_str(lm, u->chess_idx, cid_tmp);
        const char *char_id_str = NULL;
        if (lm->data_store && cid_str && cid_str[0]) {
            int32_t dci = sh_data_find_chess(lm->data_store, cid_str);
            if (dci >= 0) {
                if (u->star >= 2 && lm->data_store->chess[dci].golden_id[0] != '\0') {
                    cid_str = lm->data_store->chess[dci].golden_id;
                }
                if (lm->data_store->chess[dci].char_id[0] != '\0') {
                    char_id_str = lm->data_store->chess[dci].char_id;
                }
            }
        }
        int32_t tier = (cat && u->chess_idx >= 0 && u->chess_idx < cat->num_chess)
                           ? (int32_t)cat->chess[u->chess_idx].tier : 1;
        JBUF_LIT(&jb, "{\"id\":");
        jbuf_str(&jb, cid_str);
        if (char_id_str) {
            char skin_buf[64];
            if (lm_seat_skin_for(lm, seat, char_id_str, skin_buf, sizeof(skin_buf))) {
                JBUF_LIT(&jb, ",\"skinId\":");
                jbuf_str(&jb, skin_buf);
            }
        }
        JBUF_LIT(&jb, ",\"golden\":");
        jbuf_bool(&jb, u->star >= 2);
        JBUF_LIT(&jb, ",\"tier\":");
        jbuf_i64(&jb, tier);
        JBUF_LIT(&jb, ",\"items\":[");
        for (int32_t k = 0; k < u->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
            if (k > 0) jbuf_char(&jb, ',');
            char itmp[32];
            jbuf_str(&jb, resolve_item_id_str(lm, u->items[k], itmp));
        }
        JBUF_LIT(&jb, "]}");
    }
    JBUF_LIT(&jb, "],\"bonds\":");
    emit_bond_array(&jb, lm, p, false, true);
    JBUF_LIT(&jb, ",\"stats\":{\"dmgDealt\":");
    jbuf_i64(&jb, lm_round_i64(ls->total_dmg_dealt));
    JBUF_LIT(&jb, ",\"kills\":");
    jbuf_i64(&jb, ls->total_kills);
    JBUF_LIT(&jb, ",\"leaks\":");
    jbuf_i64(&jb, ls->total_leaks);
    JBUF_LIT(&jb, ",\"gold\":");
    jbuf_i64(&jb, ls->gold_spent);
    JBUF_LIT(&jb, ",\"refreshes\":");
    jbuf_i64(&jb, ls->refreshes);
    JBUF_LIT(&jb, ",\"merges\":");
    jbuf_i64(&jb, ls->merges);
    JBUF_LIT(&jb, ",\"itemsEquipped\":");
    jbuf_i64(&jb, ls->items_equipped);
    JBUF_LIT(&jb, ",\"bossDamage\":");
    jbuf_i64(&jb, lm_round_i64(ls->total_boss_dmg));
    JBUF_LIT(&jb, ",\"activatedLayers\":");
    jbuf_i64(&jb, lm_seat_activated_layers(lm, seat));
    JBUF_LIT(&jb, ",\"lpLost\":");
    jbuf_i64(&jb, ls->lp_lost);
    JBUF_LIT(&jb, ",\"perfectRounds\":");
    jbuf_i64(&jb, ls->perfect_rounds);
    JBUF_LIT(&jb, "},\"title\":null,\"trophies\":");
    jbuf_i64(&jb, ls->ai_takeover_round > 0 ? 0 : lm_trophies_for(lm, p_rounds, false));
    JBUF_LIT(&jb, ",\"reward\":");
    jbuf_i64(&jb, ls->ai_takeover_round > 0 ? 0 : lm_reward_for(lm, p_rounds));
    JBUF_LIT(&jb, "}]}");

    size_t len = jbuf_finish(&jb);
    if (len > 0u && len < cap) {
        ls->out_result_json = buf;
    } else {
        free(buf);
    }
}

int32_t sh_live_match_resolve_follow_seat(const ShLiveMatch *lm, int32_t pref_seat, int32_t exclude_seat) {
    if (!lm) return -1;
    if (pref_seat >= 0 && pref_seat < lm->match.num_players &&
        pref_seat != exclude_seat && seat_alive(lm, pref_seat)) {
        return pref_seat;
    }
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (s != exclude_seat && seat_alive(lm, s)) return s;
    }
    return -1;
}

int32_t sh_live_match_resolve_field_seat(const ShLiveMatch *lm, const char *field_id,
                                         const char *player_id, bool *out_is_unite) {
    if (out_is_unite) *out_is_unite = false;
    if (!lm) return -1;
    if (field_id && field_id[0] != '\0') {
        if (strcmp(field_id, "u") == 0) {
            if (out_is_unite) *out_is_unite = true;
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if ((lm->unite_helper_mask & (UINT32_C(1) << (uint32_t)s)) != 0u) return s;
            }
            return sh_live_match_resolve_follow_seat(lm, -1, -1);
        }
        if (field_id[0] == 'b' && field_id[1] >= '1' && field_id[1] <= '9') {
            int32_t pi = atoi(field_id + 1) - 1;
            if (pi >= 0 && pi < lm->boss_pair_count) {
                int32_t p0 = lm->boss_pairs[pi][0];
                int32_t p1 = lm->boss_pairs[pi][1];
                if (player_id && player_id[0] != '\0') {
                    if (p1 >= 0 && seat_valid(lm, p1) && strcmp(lm->player_ids[p1], player_id) == 0) return p1;
                }
                return p0;
            }
        }
        if (field_id[0] == 'n' && field_id[1] == ':') {
            const char *pid = field_id + 2;
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if (strcmp(lm->player_ids[s], pid) == 0) return s;
            }
            return -1;
        }
        if (field_id[0] == 'f' && field_id[1] >= '0' && field_id[1] <= '9') {
            int32_t fs = atoi(field_id + 1);
            if (seat_valid(lm, fs)) return fs;
        }
    }
    if (player_id && player_id[0] != '\0') {
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (strcmp(lm->player_ids[s], player_id) == 0) return s;
        }
    }
    return -1;
}

size_t sh_live_match_emit_snap_for_seat(const ShLiveMatch *lm, int32_t target_seat,
                                        bool is_unite, char *buf, size_t cap) {
    if (!lm || !buf || cap == 0u) return 0u;
    if (is_unite || lm->phase == SH_PHASE_UNITE) {
        if (!lm->unite_battle) return 0u;
        return sh_wire_emit_snap(lm->unite_battle, "u", buf, cap);
    }
    if (!seat_valid(lm, target_seat)) return 0u;
    const ShBattle *b = lm_battle_of_seat(lm, target_seat);
    if (!b) return 0u;
    char fid[64];
    format_seat_field_id(fid, lm, target_seat);
    return sh_wire_emit_snap(b, fid, buf, cap);
}

int32_t sh_live_match_take_afk_removed_seat(ShLiveMatch *lm) {
    if (!lm || lm->pending_afk_removed_seat < 0) return -1;
    int32_t s = lm->pending_afk_removed_seat;
    lm->pending_afk_removed_seat = -1;
    return s;
}

/* =========================================================================
 * ShStateDelta Direct Interning Helpers
 * ========================================================================= */

uint64_t sh_live_match_intern_public_delta(ShLiveMatch *lm, int64_t now_ms) {
    if (!lm || !lm->state_delta) return 0u;
    if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) return 0u;
    size_t len = sh_live_match_emit_public_json(lm, now_ms, lm->emit_buf, lm->emit_buf_cap);
    if (len >= lm->emit_buf_cap) {
        if (!ensure_emit_buf(lm, len + 1u)) return 0u;
        len = sh_live_match_emit_public_json(lm, now_ms, lm->emit_buf, lm->emit_buf_cap);
    }
    return sh_delta_intern_snap(lm->state_delta, SH_STATE_KIND_PUBLIC,
                                (const uint8_t *)lm->emit_buf, len);
}

uint64_t sh_live_match_intern_private_delta(ShLiveMatch *lm, int32_t seat) {
    if (!lm || !lm->state_delta || !seat_valid(lm, seat)) return 0u;
    if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) return 0u;
    size_t len = sh_live_match_emit_private_json(lm, seat, lm->emit_buf, lm->emit_buf_cap);
    if (len >= lm->emit_buf_cap) {
        if (!ensure_emit_buf(lm, len + 1u)) return 0u;
        len = sh_live_match_emit_private_json(lm, seat, lm->emit_buf, lm->emit_buf_cap);
    }
    return sh_delta_intern_snap(lm->state_delta, SH_STATE_KIND_PRIVATE,
                                (const uint8_t *)lm->emit_buf, len);
}

/* =========================================================================
 * Wire Emission Helpers for sh_live_match_tick
 * ========================================================================= */

static void emit_public_frame(ShLiveMatch *lm, int64_t now_ms, ShMatchEmitFn emit_fn, void *emit_ctx) {
    if (!emit_fn) return;
    if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) return;
    size_t len = sh_live_match_emit_public_json(lm, now_ms, lm->emit_buf, lm->emit_buf_cap);
    if (len >= lm->emit_buf_cap) {
        if (!ensure_emit_buf(lm, len + 1u)) return;
        len = sh_live_match_emit_public_json(lm, now_ms, lm->emit_buf, lm->emit_buf_cap);
    }
    emit_fn(emit_ctx, SH_EMIT_ALL, "m.public", lm->emit_buf, len);
}

static void emit_private_frame(ShLiveMatch *lm, int32_t seat, ShMatchEmitFn emit_fn, void *emit_ctx) {
    if (!emit_fn || !seat_valid(lm, seat)) return;
    if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) return;
    size_t len = sh_live_match_emit_private_json(lm, seat, lm->emit_buf, lm->emit_buf_cap);
    if (len >= lm->emit_buf_cap) {
        if (!ensure_emit_buf(lm, len + 1u)) return;
        len = sh_live_match_emit_private_json(lm, seat, lm->emit_buf, lm->emit_buf_cap);
    }
    emit_fn(emit_ctx, seat, "m.private", lm->emit_buf, len);
}

static void emit_b_start_frame(ShLiveMatch *lm, int32_t seat, int64_t now_ms,
                               ShMatchEmitFn emit_fn, void *emit_ctx) {
    if (!emit_fn || !seat_valid(lm, seat)) return;
    if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) return;
    size_t len = sh_live_match_emit_b_start_json(lm, seat, now_ms, lm->emit_buf, lm->emit_buf_cap);
    if (len >= lm->emit_buf_cap) {
        if (!ensure_emit_buf(lm, len + 1u)) return;
        len = sh_live_match_emit_b_start_json(lm, seat, now_ms, lm->emit_buf, lm->emit_buf_cap);
    }
    emit_fn(emit_ctx, seat, "b.start", lm->emit_buf, len);
}

static void emit_field_frame(ShLiveMatch *lm, int32_t seat,
                             ShMatchEmitFn emit_fn, void *emit_ctx) {
    if (!emit_fn || !seat_valid(lm, seat)) return;
    if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) return;
    size_t len = sh_live_match_emit_field_json(lm, seat, lm->emit_buf, lm->emit_buf_cap);
    if (len >= lm->emit_buf_cap) {
        if (!ensure_emit_buf(lm, len + 1u)) return;
        len = sh_live_match_emit_field_json(lm, seat, lm->emit_buf, lm->emit_buf_cap);
    }
    if (lm->battles[seat]) {
        lm->seats[seat].emitted_unit_count = lm->battles[seat]->unit_count;
    }
    emit_fn(emit_ctx, seat, "m.field", lm->emit_buf, len);
}

static int32_t lm_resolve_unit_owner_seat(const ShLiveMatch *lm, const ShBattle *b,
                                          int32_t fallback_seat, const ShUnit *u) {
    if (!lm || !b || !u) return fallback_seat;
    if (u->side == SH_SIDE_ALLY && u->player_idx >= 0 && u->player_idx < b->player_count) {
        uint32_t opid = (uint32_t)b->players[u->player_idx].id;
        for (int32_t ms = 0; ms < lm->match.num_players; ms++) {
            if (lm->match.players[ms].player_id == opid) return ms;
        }
    }
    return fallback_seat;
}

static size_t emit_spawn_events_json(const ShLiveMatch *lm, int32_t seat,
                                     const ShBattle *b, int32_t from_idx,
                                     const char *fid, char *buf, size_t cap) {
    ShJsonBuf jb;
    jbuf_init(&jb, buf, cap);
    JBUF_LIT(&jb, "{\"t\":\"b.ev\",\"fieldId\":");
    jbuf_str(&jb, fid);
    JBUF_LIT(&jb, ",\"gt\":");
    jbuf_f3(&jb, b->time);
    JBUF_LIT(&jb, ",\"ev\":[");
    bool first = true;
    for (int32_t i = from_idx; i < b->unit_count; i++) {
        const ShUnit *u = &b->units[i];
        if (!u->alive && !u->deployed) continue;
        if (!first) jbuf_char(&jb, ',');
        first = false;
        int32_t useat = lm_resolve_unit_owner_seat(lm, b, seat, u);
        JBUF_LIT(&jb, "[\"spawn\",");
        emit_battle_unit_info_json(&jb, lm, b, useat, u);
        jbuf_char(&jb, ']');
    }
    JBUF_LIT(&jb, "]}");
    if (first) return 0u;
    return jbuf_finish(&jb);
}

static void emit_result_frame(ShLiveMatch *lm, ShMatchEmitFn emit_fn, void *emit_ctx) {
    if (!emit_fn) return;
    if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) return;
    size_t len = sh_live_match_emit_result_json(lm, lm->emit_buf, lm->emit_buf_cap);
    if (len >= lm->emit_buf_cap) {
        if (!ensure_emit_buf(lm, len + 1u)) return;
        len = sh_live_match_emit_result_json(lm, lm->emit_buf, lm->emit_buf_cap);
    }
    emit_fn(emit_ctx, SH_EMIT_ALL, "m.result", lm->emit_buf, len);
}

static void lm_cache_damage_json(ShLiveMatch *lm, const char *json, size_t len) {
    if (!lm || !json || len == 0u) return;
    char *cp = (char *)malloc(len + 1u);
    if (!cp) return;
    memcpy(cp, json, len);
    cp[len] = '\0';
    free(lm->last_damage_json);
    lm->last_damage_json = cp;
    lm->last_damage_len = len;
}

static size_t lm_build_damage_json(const ShLiveMatch *lm, bool frozen, char *buf, size_t cap) {
    if (!lm || !buf || cap == 0u) return 0u;
    char mid_str[32];
    format_match_id_str(mid_str, lm->match.match_id);
    bool is_boss = (lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active;
    const char *phase_str = lm->hidden_core_active ? "hidden" : (is_boss ? "boss" : "normal");

    const ShBattle *battle_ptrs[SH_MAX_PLAYER_CAPACITY];
    int32_t pidx_arr[SH_MAX_PLAYER_CAPACITY];
    const char *pid_ptrs[SH_MAX_PLAYER_CAPACITY];
    const char *pname_ptrs[SH_MAX_PLAYER_CAPACITY];
    int32_t np = lm->match.num_players;
    if (np > SH_MAX_PLAYER_CAPACITY) np = SH_MAX_PLAYER_CAPACITY;
    bool any_battle = false;

    if (lm->phase == SH_PHASE_UNITE && lm->unite_battle) {
        phase_str = "unite";
        const ShBattle *ub = lm->unite_battle;
        for (int32_t s = 0; s < np; s++) {
            battle_ptrs[s] = NULL;
            pidx_arr[s] = -1;
            pid_ptrs[s] = lm->player_ids[s];
            pname_ptrs[s] = lm->player_names[s];
            if ((lm->unite_helper_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            uint32_t spid = lm->match.players[s].player_id;
            for (int32_t pi = 0; pi < ub->player_count; pi++) {
                if ((uint32_t)ub->players[pi].id == spid) {
                    battle_ptrs[s] = ub;
                    pidx_arr[s] = pi;
                    any_battle = true;
                    break;
                }
            }
        }
    } else {
        for (int32_t s = 0; s < np; s++) {
            const ShBattle *b = lm_battle_of_seat(lm, s);
            battle_ptrs[s] = NULL;
            pidx_arr[s] = -1;
            pid_ptrs[s] = lm->player_ids[s];
            pname_ptrs[s] = lm->player_names[s];
            if (!b) continue;
            int32_t found_pi = 0;
            uint32_t spid = lm->match.players[s].player_id;
            for (int32_t pi = 0; pi < b->player_count; pi++) {
                if ((uint32_t)b->players[pi].id == spid) { found_pi = pi; break; }
            }
            battle_ptrs[s] = b;
            pidx_arr[s] = found_pi;
            any_battle = true;
            if (b->cfg.kind == SH_BATTLE_UNITE) phase_str = "unite";
            else if (b->cfg.kind == SH_BATTLE_HIDDEN) phase_str = "hidden";
            else if (b->cfg.kind == SH_BATTLE_BOSS) phase_str = "boss";
        }
    }
    if (!any_battle) return 0u;
    return sh_wire_emit_match_damage_multi_ex(battle_ptrs, pidx_arr, np, mid_str, phase_str,
                                              lm->round, frozen, pid_ptrs, pname_ptrs,
                                              lm->gd, buf, cap);
}

static void emit_match_damage_frame(ShLiveMatch *lm, bool frozen,
                                    ShMatchEmitFn emit_fn, void *emit_ctx) {
    if (!emit_fn || !lm) return;
    if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) return;

    size_t len = lm_build_damage_json(lm, frozen, lm->emit_buf, lm->emit_buf_cap);
    if (len >= lm->emit_buf_cap && ensure_emit_buf(lm, len + 1u)) {
        len = lm_build_damage_json(lm, frozen, lm->emit_buf, lm->emit_buf_cap);
    }
    if (len > 0u && len < lm->emit_buf_cap) {
        lm_cache_damage_json(lm, lm->emit_buf, len);
        emit_fn(emit_ctx, SH_EMIT_ALL, "m.damage", lm->emit_buf, len);
    }
}

size_t sh_live_match_emit_damage_snapshot(const ShLiveMatch *lm, char *buf, size_t cap) {
    if (!lm || !buf || cap == 0u) return 0u;
    if (sh_phase_is_combat(lm->phase)) {
        size_t len = lm_build_damage_json(lm, false, buf, cap);
        if (len > 0u) return len;
    }
    if (lm->last_damage_json && lm->last_damage_len > 0u) {
        /* Return frozen copy of last battle's m.damage */
        size_t n = lm->last_damage_len;
        if (n >= cap) return n;
        memcpy(buf, lm->last_damage_json, n + 1u);
        char *live_pos = strstr(buf, "\"status\":\"live\"");
        if (live_pos && n + 2u < cap) {
            /* Replace "live" (4 chars) with "frozen" (6 chars) */
            size_t tail_off = (size_t)(live_pos - buf) + 14u;
            memmove(buf + tail_off + 2u, buf + tail_off, n - tail_off + 1u);
            memcpy(live_pos + 10u, "frozen", 6u);
            n += 2u;
        }
        return n;
    }
    return 0u;
}

static void emit_peek_frame(ShLiveMatch *lm, int32_t seat,
                            ShMatchEmitFn emit_fn, void *emit_ctx) {
    if (!emit_fn || !seat_valid(lm, seat)) return;
    if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) return;

    ShJsonBuf jb;
    jbuf_init(&jb, lm->emit_buf, lm->emit_buf_cap);
    JBUF_LIT(&jb, "{\"t\":\"m.peek\",\"seq\":");
    jbuf_u64(&jb, lm->seq);
    JBUF_LIT(&jb, ",\"ops\":{");
    bool first_s = true;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (s == seat || !seat_alive(lm, s)) continue;
        if (!first_s) jbuf_char(&jb, ',');
        first_s = false;
        jbuf_str(&jb, lm->player_ids[s]);
        JBUF_LIT(&jb, ":[");
        const ShMatchPlayer *mp = &lm->match.players[s];
        bool first_u = true;
        for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
            const ShMatchUnit *u = &mp->board[i];
            if (!u->active || u->kind != SH_PIECE_CHESS) continue;
            if (!first_u) jbuf_char(&jb, ',');
            first_u = false;
            char ctmp[32];
            const char *cid_s = resolve_chess_id_str(lm, u->chess_idx, ctmp);
            const char *out_id = cid_s;
            if (lm->data_store) {
                int32_t dci = sh_data_find_chess(lm->data_store, cid_s);
                if (dci >= 0 && lm->data_store->chess[dci].char_id[0] != '\0') {
                    out_id = lm->data_store->chess[dci].char_id;
                }
            }
            JBUF_LIT(&jb, "{\"id\":");
            jbuf_str(&jb, out_id);
            if (u->star >= 2) {
                JBUF_LIT(&jb, ",\"golden\":1");
            }
            if (u->item_count > 0) {
                JBUF_LIT(&jb, ",\"eq\":[");
                for (int32_t k = 0; k < u->item_count && k < SH_MATCH_MAX_EQUIP; k++) {
                    if (k > 0) jbuf_char(&jb, ',');
                    int32_t is_fused = 0;
                    if (lm->data_store) {
                        char itmp[32];
                        const char *iid_s = resolve_item_id_str(lm, u->items[k], itmp);
                        int32_t dii = sh_data_find_item(lm->data_store, iid_s);
                        if (dii >= 0 && lm->data_store->items[dii].is_golden) is_fused = 1;
                    }
                    jbuf_i64(&jb, is_fused);
                }
                jbuf_char(&jb, ']');
            }
            jbuf_char(&jb, '}');
        }
        jbuf_char(&jb, ']');
    }
    JBUF_LIT(&jb, "}}");
    size_t len = jbuf_finish(&jb);
    if (len > 0u && len < lm->emit_buf_cap) {
        emit_fn(emit_ctx, seat, "m.peek", lm->emit_buf, len);
    }
}

static void emit_unit_stats_frame(ShLiveMatch *lm, int32_t seat,
                                  ShMatchEmitFn emit_fn, void *emit_ctx) {
    if (!emit_fn || !seat_valid(lm, seat)) return;
    if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) return;

    const ShMatchPlayer *mp = &lm->match.players[seat];

    /* Build a real 0-tick preview ShBattle when in prep (lm->battles[seat] == NULL)
     * so equipment, active bonds, bands, tactics, and battleStart hooks are reflected identically to upstream. */
    ShBattle *prev_b = NULL;
    ShCombatSystemsSpec *cspec = NULL;
    if (!lm->battles[seat] && lm->data_store) {
        if (!lm->battle_buses[seat]) {
            lm->battle_buses[seat] = (ShHookBus *)calloc(1u, sizeof(ShHookBus));
            if (lm->battle_buses[seat]) sh_hooks_init(lm->battle_buses[seat]);
        }
        if (!lm->battle_kits[seat])    lm->battle_kits[seat]    = sh_kit_runtime_create();
        if (!lm->battle_systems[seat]) lm->battle_systems[seat] = (ShCombatSystemsCtx *)calloc(1u, sizeof(ShCombatSystemsCtx));
        cspec = (ShCombatSystemsSpec *)calloc(1u, sizeof(ShCombatSystemsSpec));

        ShBattleConfig bcfg;
        sh_battle_config_default(&bcfg);
        bcfg.seed = (lm->match_seed ^ ((uint32_t)(lm->round + 1) * UINT32_C(2654435761)) ^ (uint32_t)(seat + 1));
        if (bcfg.seed == 0u) bcfg.seed = 1u;
        bcfg.kind = SH_BATTLE_NORMAL;
        bcfg.rect = (ShRect){ 9, 12, 0, 10 };
        bcfg.time_limit = 60.0;
        prev_b = sh_battle_create(&bcfg);
        if (prev_b) {
            sh_battle_reserve(prev_b, 32, 8, 16, 16);
            if (lm->battle_buses[seat]) {
                sh_hooks_reset(lm->battle_buses[seat]);
                sh_battle_attach_hooks(prev_b, lm->battle_buses[seat]);
            }
            const ShGrid *grid = get_active_grid(lm);
            if (grid) sh_battle_attach_shared_grid(prev_b, grid);
            sh_battle_add_player(prev_b, (int32_t)mp->player_id, 0, false, true);
            if (lm->battle_kits[seat] && lm->battle_buses[seat]) {
                sh_kit_runtime_reset(lm->battle_kits[seat]);
                sh_kit_runtime_install(lm->battle_kits[seat], prev_b, lm->battle_buses[seat], lm->opkit_registry);
            }
            if (cspec && lm->battle_systems[seat]) {
                sh_combat_systems_spec_init(cspec);
                cspec->ctx = lm->battle_systems[seat];
                ShCsysPlayerSpec *ps = &cspec->players[0];
                char bnd_tmp[32];
                const char *bstr = resolve_band_id_str(lm, seat, bnd_tmp);
                if (bstr) copy_str_bounded(ps->band_id, sizeof(ps->band_id), bstr);
                ps->is_standard_mode = (parse_difficulty_idx(lm->difficulty) == 0);
                ps->gained_chess_round = lm->rules_rt ? lm->rules_rt->seats[seat].round_gained_chess : 0;
                if (lm->rules_rt && lm->rules_catalog) {
                    const ShRulesSeatState *rst = &lm->rules_rt->seats[seat];
                    int32_t rnb = lm->rules_catalog->bond_count;
                    if (rnb > SH_RULES_MAX_BONDS) rnb = SH_RULES_MAX_BONDS;
                    for (int32_t rbi = 0; rbi < rnb; rbi++) {
                        int32_t fbid = sh_bonds_full_id_from_name(lm->rules_catalog->bonds[rbi].bond_id);
                        if (fbid < 0 || fbid >= SH_FBOND_COUNT) continue;
                        bool active = (rst->bond_active_mask & (UINT32_C(1) << (uint32_t)rbi)) != 0u;
                        ps->bonds[fbid].active = active;
                        ps->bonds[fbid].count = rst->bond_counts[rbi];
                        ps->bonds[fbid].tier = rst->bond_tiers[rbi];
                        ps->bonds[fbid].layers = rst->layers[rbi];
                        ps->bonds[fbid].temp_layers = rst->temp_layers[rbi];
                    }
                }
            }
            spawn_player_board_into_battle(lm, seat, prev_b, lm->battle_kits[seat], cspec);
            if (cspec && lm->battle_systems[seat]) {
                (void)sh_combat_systems_full_attach(prev_b, lm->data_store, cspec);
            }
            sh_battle_start(prev_b);
        }
    }

    ShJsonBuf jb;
    jbuf_init(&jb, lm->emit_buf, lm->emit_buf_cap);
    JBUF_LIT(&jb, "{\"t\":\"m.unitStats\",\"seq\":");
    jbuf_i64(&jb, lm->seat_unit_stats_seq[seat]);
    JBUF_LIT(&jb, ",\"round\":");
    jbuf_i64(&jb, lm->round);
    JBUF_LIT(&jb, ",\"units\":[");
    bool first = true;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        const ShMatchUnit *u = &mp->board[i];
        if (!u->active || u->kind != SH_PIECE_CHESS) continue;
        if (!first) jbuf_char(&jb, ',');
        first = false;

        char ctmp[32];
        const char *cid_s = resolve_chess_id_str(lm, u->chess_idx, ctmp);
        const char *def_id_str = cid_s;
        const ShUnitDefEntry *gd_e = resolve_chess_def(lm, u->chess_idx);

        double base_hp = gd_e ? gd_e->base.max_hp : 1800.0;
        double base_atk = gd_e ? gd_e->base.atk : 350.0;
        double base_def = gd_e ? gd_e->base.def : 200.0;
        double base_res = gd_e ? gd_e->base.res : 10.0;
        double base_aspd = gd_e && gd_e->base.aspd > 0.0 ? gd_e->base.aspd : 100.0;
        double base_bat = gd_e && gd_e->base.bat > 0.0 ? gd_e->base.bat : 1.0;
        double base_blk = gd_e ? gd_e->base.block_cnt : 1.0;
        double base_ms = gd_e ? gd_e->base.move_speed : 0.0;
        double base_rt = gd_e ? gd_e->base.respawn_time : 0.0;

        const ShDataChessDef *dch_ref = NULL;
        if (lm->data_store) {
            int32_t dci = sh_data_find_chess(lm->data_store, cid_s);
            if (dci >= 0) {
                const ShDataChessDef *dch = &lm->data_store->chess[dci];
                if (u->star >= 2 && dch->golden_id[0]) {
                    int32_t gci = sh_data_find_chess(lm->data_store, dch->golden_id);
                    if (gci >= 0) dch = &lm->data_store->chess[gci];
                }
                dch_ref = dch;
                if (dch->chess_id[0] != '\0') def_id_str = dch->chess_id;
                double cm_atk = 1.1, cm_def = 1.1, cm_hp = 1.1;
                lm_seat_cult_mul(lm, seat, dch->char_id, &cm_atk, &cm_def, &cm_hp);
                base_hp = floor(dch->base.max_hp * cm_hp);
                base_atk = floor(dch->base.atk * cm_atk);
                base_def = floor(dch->base.def * cm_def);
                base_res = dch->base.res;
                base_aspd = dch->base.aspd > 0.0 ? dch->base.aspd : 100.0;
                base_bat = dch->base.bat > 0.0 ? dch->base.bat : 1.0;
                base_blk = dch->base.block_cnt;
                base_ms = dch->base.move_speed;
                base_rt = dch->base.respawn_time;
            }
        }
        double base_iv = (base_bat > 0.0 && base_aspd > 0.0) ? floor((base_bat * 100.0 / base_aspd) * 100.0 + 0.5) / 100.0 : 1.0;

        double cur_hp = base_hp, cur_atk = base_atk, cur_def = base_def, cur_res = base_res;
        double cur_iv = base_iv, cur_ms = base_ms, cur_rt = base_rt;
        int32_t cur_blk = (int32_t)lm_round_i64(base_blk);
        bool silenced = false;
        int32_t sim_id = (int32_t)u->uid;
        const ShUnit *matched_su = NULL;

        if (prev_b) {
            for (int32_t ui = 0; ui < prev_b->unit_count; ui++) {
                const ShUnit *su = &prev_b->units[ui];
                if (su->side == SH_SIDE_ALLY && su->kind == SH_KIND_OP &&
                    ((su->match_uid != 0u && su->match_uid == u->uid) ||
                     (su->match_uid == 0u && su->home_r == u->r && su->home_c == u->c))) {
                    matched_su = su;
                    sim_id = su->id;
                    if (su->s.max_hp > 0.0) cur_hp = su->s.max_hp;
                    if (su->s.atk > 0.0) cur_atk = su->s.atk;
                    cur_def = su->s.def;
                    cur_res = su->s.res;
                    if (su->s.interval > 0.0) {
                        cur_iv = floor(su->s.interval * 100.0 + 0.5) / 100.0;
                    } else if (su->s.bat > 0.0 && su->s.aspd > 0.0) {
                        cur_iv = floor((su->s.bat * 100.0 / su->s.aspd) * 100.0 + 0.5) / 100.0;
                    }
                    cur_blk = su->s.block_cnt >= 0 ? su->s.block_cnt : 0;
                    cur_ms = su->s.move_speed;
                    silenced = (su->s.flags & SH_FLAG_SILENCE) != 0u;
                    if (base_rt > 0.0) {
                        double rmul = ((su->s.redeploy_mul > 0.0) ? su->s.redeploy_mul : 1.0) *
                                      ((su->persist_redeploy_mul > 0.0) ? su->persist_redeploy_mul : 1.0);
                        cur_rt = floor(base_rt * rmul * 10.0 + 0.5) / 10.0;
                    }
                    break;
                }
            }
        }

        JBUF_LIT(&jb, "{\"id\":");
        jbuf_i64(&jb, sim_id);
        JBUF_LIT(&jb, ",\"uid\":");
        jbuf_u64(&jb, u->uid);
        JBUF_LIT(&jb, ",\"defId\":");
        jbuf_str(&jb, def_id_str);
        JBUF_LIT(&jb, ",\"hp\":");
        jbuf_i64(&jb, lm_round_i64(cur_hp));
        JBUF_LIT(&jb, ",\"alive\":true,\"maxHp\":");
        jbuf_i64(&jb, lm_round_i64(cur_hp));
        JBUF_LIT(&jb, ",\"atk\":");
        jbuf_i64(&jb, lm_round_i64(cur_atk));
        JBUF_LIT(&jb, ",\"def\":");
        jbuf_i64(&jb, lm_round_i64(cur_def));
        JBUF_LIT(&jb, ",\"res\":");
        jbuf_f3(&jb, floor(cur_res * 10.0 + 0.5) / 10.0);
        JBUF_LIT(&jb, ",\"interval\":");
        jbuf_f3(&jb, cur_iv);
        JBUF_LIT(&jb, ",\"blockCnt\":");
        jbuf_i64(&jb, cur_blk < 0 ? 0 : cur_blk);
        JBUF_LIT(&jb, ",\"moveSpeed\":");
        jbuf_f3(&jb, floor(cur_ms * 100.0 + 0.5) / 100.0);
        if (base_rt > 0.0) {
            JBUF_LIT(&jb, ",\"respawnTime\":");
            jbuf_f3(&jb, cur_rt);
        }
        JBUF_LIT(&jb, ",\"base\":{\"maxHp\":");
        jbuf_i64(&jb, lm_round_i64(base_hp));
        JBUF_LIT(&jb, ",\"atk\":");
        jbuf_i64(&jb, lm_round_i64(base_atk));
        JBUF_LIT(&jb, ",\"def\":");
        jbuf_i64(&jb, lm_round_i64(base_def));
        JBUF_LIT(&jb, ",\"res\":");
        jbuf_f3(&jb, floor(base_res * 10.0 + 0.5) / 10.0);
        JBUF_LIT(&jb, ",\"interval\":");
        jbuf_f3(&jb, base_iv);
        JBUF_LIT(&jb, ",\"blockCnt\":");
        jbuf_i64(&jb, lm_round_i64(base_blk) < 0 ? 0 : lm_round_i64(base_blk));
        JBUF_LIT(&jb, ",\"moveSpeed\":");
        jbuf_f3(&jb, floor(base_ms * 100.0 + 0.5) / 100.0);
        if (base_rt > 0.0) {
            JBUF_LIT(&jb, ",\"respawnTime\":");
            jbuf_f3(&jb, floor(base_rt * 10.0 + 0.5) / 10.0);
        }
        JBUF_LIT(&jb, "}");
        if (matched_su && prev_b && matched_su->ally_idx >= 0 && prev_b->ally_ranges &&
            prev_b->ally_ranges[matched_su->ally_idx].rel_range_count > 0) {
            const ShAllyRange *ar = &prev_b->ally_ranges[matched_su->ally_idx];
            JBUF_LIT(&jb, ",\"range\":[");
            int32_t rc = ar->rel_range_count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : ar->rel_range_count;
            for (int32_t k = 0; k < rc; k++) {
                if (k > 0) jbuf_char(&jb, ',');
                jbuf_char(&jb, '[');
                jbuf_i64(&jb, ar->rel_range_rc[k * 2]);
                jbuf_char(&jb, ',');
                jbuf_i64(&jb, ar->rel_range_rc[k * 2 + 1]);
                jbuf_char(&jb, ']');
            }
            jbuf_char(&jb, ']');
        } else if (dch_ref && dch_ref->rel_range_count > 0) {
            JBUF_LIT(&jb, ",\"range\":[");
            int32_t rc = dch_ref->rel_range_count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : dch_ref->rel_range_count;
            for (int32_t k = 0; k < rc; k++) {
                if (k > 0) jbuf_char(&jb, ',');
                jbuf_char(&jb, '[');
                jbuf_i64(&jb, dch_ref->rel_range_rc[k * 2]);
                jbuf_char(&jb, ',');
                jbuf_i64(&jb, dch_ref->rel_range_rc[k * 2 + 1]);
                jbuf_char(&jb, ']');
            }
            jbuf_char(&jb, ']');
        }
        JBUF_LIT(&jb, ",\"dir\":");
        jbuf_str(&jb, dir_name(u->dir));
        JBUF_LIT(&jb, ",\"silenced\":");
        jbuf_bool(&jb, silenced);
        jbuf_char(&jb, '}');
    }
    JBUF_LIT(&jb, "]}");
    size_t len = jbuf_finish(&jb);
    if (prev_b) sh_battle_destroy(prev_b);
    free(cspec);
    if (len > 0u && len < lm->emit_buf_cap) {
        emit_fn(emit_ctx, seat, "m.unitStats", lm->emit_buf, len);
    }
}

static void emit_battle_frames(ShLiveMatch *lm, int32_t seat, ShBattle *b,
                               bool emit_dmg, bool force_final,
                               ShMatchEmitFn emit_fn, void *emit_ctx) {
    if (!emit_fn || !b) return;
    if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) return;

    ShLiveSeat *ls = &lm->seats[seat];
    int32_t partner = (lm->seat_boss_partner[seat] >= 0 && seat_valid(lm, lm->seat_boss_partner[seat]) &&
                       lm->battles[lm->seat_boss_partner[seat]] == NULL)
                          ? lm->seat_boss_partner[seat]
                          : -1;
    char fid[64];
    format_seat_field_id(fid, lm, seat);
    char bid[64];
    format_battle_id_str(bid, lm, seat);

    if (b->unit_count > ls->emitted_unit_count) {
        size_t sp_len = emit_spawn_events_json(lm, seat, b, ls->emitted_unit_count,
                                               fid, lm->emit_buf, lm->emit_buf_cap);
        if (sp_len >= lm->emit_buf_cap) {
            if (ensure_emit_buf(lm, sp_len + 1u)) {
                sp_len = emit_spawn_events_json(lm, seat, b, ls->emitted_unit_count,
                                                fid, lm->emit_buf, lm->emit_buf_cap);
            }
        }
        ls->emitted_unit_count = b->unit_count;
        if (sp_len > 0u && sp_len < lm->emit_buf_cap) {
            emit_fn(emit_ctx, seat, "b.ev", lm->emit_buf, sp_len);
            if (partner >= 0) emit_fn(emit_ctx, partner, "b.ev", lm->emit_buf, sp_len);
        }
    }

    bool do_snap = force_final || (b->tick_count - ls->last_snap_tick >= lm->wire.snapshot_every);
    if (do_snap) {
        size_t len = sh_wire_emit_snap(b, fid, lm->emit_buf, lm->emit_buf_cap);
        if (len >= lm->emit_buf_cap) {
            if (ensure_emit_buf(lm, len + 1u)) {
                len = sh_wire_emit_snap(b, fid, lm->emit_buf, lm->emit_buf_cap);
            }
        }
        if (len < lm->emit_buf_cap) {
            emit_fn(emit_ctx, seat, "b.snap", lm->emit_buf, len);
            if (partner >= 0) emit_fn(emit_ctx, partner, "b.snap", lm->emit_buf, len);
            ls->last_snap_tick = b->tick_count;
            sh_wire_tracker_mark_snap(&lm->wire, b);
        }
    }

    bool do_sync = force_final ||
                   (b->tick_count > ls->last_sync_tick &&
                    (sh_is_sync_tick(b) || b->tick_count - ls->last_sync_tick >= SH_SYNC_TICKS));
    if (do_sync) {
        size_t len = sh_wire_emit_sync(b, bid, lm->emit_buf, lm->emit_buf_cap);
        if (len >= lm->emit_buf_cap) {
            if (ensure_emit_buf(lm, len + 1u)) {
                len = sh_wire_emit_sync(b, bid, lm->emit_buf, lm->emit_buf_cap);
            }
        }
        if (len < lm->emit_buf_cap) {
            emit_fn(emit_ctx, seat, "b.sync", lm->emit_buf, len);
            if (partner >= 0) emit_fn(emit_ctx, partner, "b.sync", lm->emit_buf, len);
            ls->last_sync_tick = b->tick_count;
            sh_wire_tracker_mark_sync(&lm->wire, b);
        }
    }

    if (emit_dmg || force_final) {
        bool all_finished = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (lm->battles[s] && !lm->battles[s]->finished) {
                all_finished = false;
                break;
            }
        }
        emit_match_damage_frame(lm, all_finished, emit_fn, emit_ctx);
    }

    ShEventRing *ev_ring = (seat >= 0 && seat < SH_MAX_PLAYER_CAPACITY && lm->seat_events[seat])
                               ? lm->seat_events[seat]
                               : &lm->events;
    if (seat >= 0 && seat < SH_MAX_PLAYER_CAPACITY && lm->seat_vis[seat] && ev_ring) {
        lm_battle_vis_diff(b, (LmSeatVisCache *)lm->seat_vis[seat], ev_ring);
    }
    if (ev_ring->count > 0u) {
        size_t len = sh_wire_emit_events(ev_ring, fid, b->time,
                                         lm->emit_buf, lm->emit_buf_cap);
        if (len >= lm->emit_buf_cap) {
            if (ensure_emit_buf(lm, len + 1u)) {
                len = sh_wire_emit_events(ev_ring, fid, b->time,
                                          lm->emit_buf, lm->emit_buf_cap);
            }
        }
        if (len > 0u && len < lm->emit_buf_cap) {
            emit_fn(emit_ctx, seat, "b.ev", lm->emit_buf, len);
            if (partner >= 0) emit_fn(emit_ctx, partner, "b.ev", lm->emit_buf, len);
        }
    }
}

static bool start_unite_phase(ShLiveMatch *lm, int64_t now_ms);

/* =========================================================================
 * Combat Stepping & Round Settlement
 * ========================================================================= */

static void step_combat_phase(ShLiveMatch *lm, int64_t now_ms,
                              ShMatchEmitFn emit_fn, void *emit_ctx) {
    int64_t dt_ms = now_ms - lm->last_tick_ms;
    if (dt_ms < 0) dt_ms = 0;
    lm->last_tick_ms = now_ms;

    double eff_speed = (double)lm->combat_speed * (lm->data_store ? 2.0 : 1.0);
    lm->combat_accum_ms += (double)dt_ms * eff_speed;
    const double tick_ms = 1000.0 * SH_TICK; /* 33.3333... ms */
    int32_t total_ticks = (int32_t)floor(lm->combat_accum_ms / tick_ms);
    if (total_ticks > 0) {
        lm->combat_accum_ms -= (double)total_ticks * tick_ms;
        if (lm->cfg.max_ticks_per_step > 0 && total_ticks > lm->cfg.max_ticks_per_step) {
            total_ticks = lm->cfg.max_ticks_per_step;
        }
    }

    bool is_boss = (lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active;
    int32_t chunk_size = lm->wire.snapshot_every > 0 ? lm->wire.snapshot_every : SH_SNAPSHOT_EVERY;
    int32_t remaining = total_ticks;

    /* Always perform at least one emission check even if total_ticks == 0 */
    bool first_iter = true;
    while (remaining > 0 || first_iter) {
        first_iter = false;
        int32_t step_n = remaining > chunk_size ? chunk_size : remaining;
        remaining -= step_n;

        ShBattle *active_battles[SH_MAX_PLAYER_CAPACITY];
        int32_t active_seats[SH_MAX_PLAYER_CAPACITY];
        int32_t n_active = 0;

        for (int32_t s = 0; s < lm->match.num_players; s++) {
            ShBattle *b = lm->battles[s];
            if (b && !b->finished) {
                active_battles[n_active] = b;
                active_seats[n_active] = s;
                n_active++;
            }
        }

        double prev_boss_t = (is_boss && n_active > 0) ? active_battles[0]->time : 0.0;
        if (n_active > 0 && step_n > 0) {
            if (lm->battle_pool && n_active > 1) {
                sh_pool_step_batch(lm->battle_pool, active_battles, n_active, step_n);
            } else {
                for (int32_t i = 0; i < n_active; i++) {
                    sh_battle_advance(active_battles[i], step_n);
                }
            }
        }

        /* Synchronize shared boss HP across all active seats + official overtime LP drain */
        if (is_boss && n_active > 0) {
            double total_delta = 0.0;
            for (int32_t i = 0; i < n_active; i++) {
                int32_t s = active_seats[i];
                ShBattle *b = active_battles[i];
                double dealt = lm->seats[s].prev_boss_hp - b->shared_boss_hp;
                if (dealt > 0.0) {
                    total_delta += dealt;
                }
            }
            /* Attribute per-seat boss damage accurately (works for 2P paired boss fields!) */
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                ShBattle *sb = lm_battle_of_seat(lm, s);
                if (!sb) continue;
                int32_t pi = -1;
                uint32_t spid = lm->match.players[s].player_id;
                for (int32_t k = 0; k < sb->player_count; k++) {
                    if ((uint32_t)sb->players[k].id == spid) { pi = k; break; }
                }
                if (pi >= 0) {
                    double cur_bd = sb->players[pi].boss_dmg;
                    double delta_s = cur_bd - lm->seats[s].prev_battle_boss_dmg;
                    if (delta_s > 0.0) {
                        lm->seats[s].prev_battle_boss_dmg = cur_bd;
                        lm->seats[s].total_boss_dmg += delta_s;
                        /* 20% / 50% / 80% boss HP hit ticker milestones */
                        if (lm->shared_boss_max_hp > 0.0) {
                            double ratio = lm->seats[s].total_boss_dmg / lm->shared_boss_max_hp;
                            static const double kMs[3] = { 0.20, 0.50, 0.80 };
                            static const int32_t kPct[3] = { 20, 50, 80 };
                            for (int32_t mi = 0; mi < 3; mi++) {
                                uint8_t bit = (uint8_t)(1u << (uint32_t)mi);
                                if (ratio >= kMs[mi] && (lm->seats[s].boss_dmg_milestone_mask & bit) == 0u) {
                                    lm->seats[s].boss_dmg_milestone_mask |= bit;
                                    char tmsg[192];
                                    snprintf(tmsg, sizeof(tmsg), "%s 对领袖造成了 %d%% 累计伤害",
                                             lm->player_names[s], kPct[mi]);
                                    lm_push_ticker(lm, "BOSS_HIT", 2 + mi, lm->player_ids[s], tmsg);
                                }
                            }
                        }
                    }
                }
            }
            if (total_delta > 0.0) {
                lm->shared_boss_hp -= total_delta;
                if (lm->shared_boss_hp < 0.0) lm->shared_boss_hp = 0.0;
                lm->dirty_public = true;
            }
            /* Boss overtime LP drain (1 LP/s after overtime_after_sec) in real SP data mode */
            bool overtime_defeat = false;
            if (lm->data_store != NULL && lm->shared_boss_hp > 0.0) {
                double ot_after = (lm->rules_rt && lm->rules_rt->hidden_core.overtime_after_sec > 0.0)
                                      ? lm->rules_rt->hidden_core.overtime_after_sec
                                      : 150.0;
                double cur_t = active_battles[0]->time;
                if (cur_t > ot_after) {
                    int32_t prev_s = (prev_boss_t > ot_after) ? (int32_t)floor(prev_boss_t - ot_after) : 0;
                    int32_t cur_s  = (int32_t)floor(cur_t - ot_after);
                    int32_t drain = cur_s - prev_s;
                    if (drain > 0) {
                        lm->team_lp -= drain;
                        if (lm->team_lp <= 0) {
                            lm->team_lp = 0;
                            overtime_defeat = true;
                        }
                        lm_sync_team_lp(lm);
                        lm->dirty_public = true;
                    }
                }
            }
            for (int32_t i = 0; i < n_active; i++) {
                int32_t s = active_seats[i];
                ShBattle *b = active_battles[i];
                b->shared_boss_hp = lm->shared_boss_hp;
                for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                    ShUnit *eu = &b->units[b->enemy_slots[ei]];
                    if (eu->alive && eu->is_boss) {
                        eu->hp = lm->shared_boss_hp;
                    }
                }
                lm->seats[s].prev_boss_hp = lm->shared_boss_hp;
                if (lm->shared_boss_hp <= 0.0 && !b->finished) {
                    b->finished = true;
                    b->reason = SH_END_CLEARED;
                } else if (overtime_defeat && !b->finished) {
                    b->finished = true;
                    b->reason = SH_END_TIMEOUT;
                }
            }
            if (sh_wire_tracker_record_boss(&lm->wire, active_battles[0]) && emit_fn) {
                char bid[64];
                format_battle_id_str(bid, lm, active_seats[0]);
                if (ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) {
                    size_t len = sh_wire_emit_ext(&lm->wire, bid, lm->emit_buf, lm->emit_buf_cap);
                    if (len > 0u && len < lm->emit_buf_cap) {
                        emit_fn(emit_ctx, SH_EMIT_ALL, "b.ext", lm->emit_buf, len);
                    }
                }
            }
            /* Throttled b.pool broadcast (<= 4Hz, forced on boss clear/overtime) */
            int64_t cur_hp_i = lm_round_i64(lm->shared_boss_hp > 0.0 ? lm->shared_boss_hp : 0.0);
            bool force_pool = (lm->shared_boss_hp <= 0.0 || overtime_defeat);
            if (emit_fn && (force_pool ||
                ((now_ms - lm->last_b_pool_emit_ms >= 250) &&
                 (cur_hp_i != lm->last_b_pool_hp_sent || lm->team_lp != lm->last_b_pool_team_lp_sent)))) {
                char pbuf[512];
                ShJsonBuf pjb;
                jbuf_init(&pjb, pbuf, sizeof(pbuf));
                JBUF_LIT(&pjb, "{\"t\":\"b.pool\",\"hp\":");
                jbuf_i64(&pjb, cur_hp_i);
                JBUF_LIT(&pjb, ",\"max\":");
                jbuf_i64(&pjb, lm_round_i64(lm->shared_boss_max_hp));
                JBUF_LIT(&pjb, ",\"teamLp\":");
                jbuf_i64(&pjb, lm->team_lp);
                JBUF_LIT(&pjb, ",\"acked\":{");
                bool fa = true;
                for (int32_t pi = 0; pi < lm->boss_pair_count; pi++) {
                    int32_t p0 = lm->boss_pairs[pi][0];
                    if (!seat_valid(lm, p0)) continue;
                    int32_t p1 = lm->boss_pairs[pi][1];
                    double pdmg = lm->seats[p0].total_boss_dmg +
                                  ((p1 >= 0 && seat_valid(lm, p1)) ? lm->seats[p1].total_boss_dmg : 0.0);
                    char fid[64];
                    format_seat_field_id(fid, lm, p0);
                    if (!fa) jbuf_char(&pjb, ',');
                    fa = false;
                    jbuf_str(&pjb, fid);
                    jbuf_char(&pjb, ':');
                    jbuf_i64(&pjb, lm_round_i64(pdmg));
                }
                JBUF_LIT(&pjb, "}}");
                size_t plen = jbuf_finish(&pjb);
                if (plen > 0u && plen < sizeof(pbuf)) {
                    emit_fn(emit_ctx, SH_EMIT_ALL, "b.pool", pbuf, plen);
                    lm->last_b_pool_emit_ms = now_ms;
                    lm->last_b_pool_hp_sent = cur_hp_i;
                    lm->last_b_pool_team_lp_sent = lm->team_lp;
                }
            }
        }

        bool emit_dmg = sh_wire_tracker_poll_damage(&lm->wire, now_ms);
        bool all_done = true;

        for (int32_t s = 0; s < lm->match.num_players; s++) {
            ShBattle *b = lm->battles[s];
            ShLiveSeat *ls = &lm->seats[s];
            if (!b) continue;

            /* Sync kill/leak counters (real per-unit die/leak tuples are pushed by battle hooks) */
            if (b->killed > ls->prev_killed) ls->prev_killed = b->killed;
            if (b->leaked_count > ls->prev_leaked) {
                int32_t cur_lpr = (b->player_count > 0 && b->players[0].leak_lpr > 0)
                                      ? b->players[0].leak_lpr : b->leaked_count;
                if (is_boss && lm->data_store != NULL) {
                    int32_t delta_lpr = cur_lpr - ls->pending_lp_loss;
                    if (delta_lpr > 0) {
                        ls->pending_lp_loss = cur_lpr;
                        lm->team_lp -= delta_lpr;
                        if (lm->team_lp < 0) lm->team_lp = 0;
                        lm_sync_team_lp(lm);
                        lm->dirty_public = true;
                        if (lm->team_lp <= 0) {
                            for (int32_t bs = 0; bs < lm->match.num_players; bs++) {
                                if (lm->battles[bs] && !lm->battles[bs]->finished) {
                                    lm->battles[bs]->finished = true;
                                    lm->battles[bs]->reason = SH_END_TIMEOUT;
                                }
                            }
                        }
                    }
                } else if (cur_lpr != ls->pending_lp_loss) {
                    ls->pending_lp_loss = cur_lpr;
                    lm->dirty_public = true;
                }
                ls->prev_leaked = b->leaked_count;
            }

            bool just_finished = b->finished && !ls->battle_done;
            if (just_finished) {
                ls->battle_done = true;
                ls->last_result = sh_battle_result(b);
            }
            if (!b->finished) all_done = false;

            if (!ls->battle_done || just_finished) {
                emit_battle_frames(lm, s, b, emit_dmg, just_finished, emit_fn, emit_ctx);
            }
        }

        if (all_done) {
            if (!is_boss && start_unite_phase(lm, now_ms)) {
                return;
            }
            enter_phase(lm, SH_PHASE_SETTLE, now_ms);
            return;
        }
    }

    /* Combat wall-clock timeout safeguard */
    if (now_ms >= lm->phase_deadline_ms) {
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            ShBattle *b = lm->battles[s];
            ShLiveSeat *ls = &lm->seats[s];
            if (b && !ls->battle_done) {
                b->finished = true;
                b->reason = SH_END_TIMEOUT;
                ls->battle_done = true;
                ls->last_result = sh_battle_result(b);
                emit_battle_frames(lm, s, b, true, true, emit_fn, emit_ctx);
            }
        }
        if (!is_boss && start_unite_phase(lm, now_ms)) {
            return;
        }
        enter_phase(lm, SH_PHASE_SETTLE, now_ms);
    }
}

/* =========================================================================
 * Live Streaming UNITE (联防) Phase
 * ========================================================================= */

static bool start_unite_phase(ShLiveMatch *lm, int64_t now_ms) {
    if (!lm || !lm->data_store || lm->match.num_players < 2) return false;

    int32_t helpers[SH_MAX_PLAYER_CAPACITY];
    int32_t helper_score[SH_MAX_PLAYER_CAPACITY];
    int32_t n_helpers = 0;
    int32_t n_leakers = 0;
    uint32_t leaker_mask = 0u;

    for (int32_t s = 0; s < lm->match.num_players; s++) {
        lm->unite_total_leaked_by_seat[s] = 0;
        lm->seats[s].unite_left = 0;
        if (!seat_alive(lm, s)) continue;
        const ShBattle *sb = lm->battles[s];
        int32_t leaks = 0;
        int32_t alive_ops = 0;
        if (sb) {
            leaks = (sb->player_count > 0 && sb->players[0].leak_lpr > 0)
                        ? sb->players[0].leak_lpr : sb->leaked_count;
            for (int32_t ai = 0; ai < sb->ally_count; ai++) {
                const ShUnit *au = &sb->units[sb->ally_slots[ai]];
                if (au->alive && au->kind == SH_KIND_OP) alive_ops++;
            }
        }
        if (leaks > 0) {
            n_leakers++;
            leaker_mask |= (UINT32_C(1) << (uint32_t)s);
        } else if (alive_ops > 0) {
            const ShMatchPlayer *mp = &lm->match.players[s];
            int32_t board_cnt = count_board_units_p(mp);
            int32_t active_b = __builtin_popcount(mp->bond_active_mask);
            int32_t lay = lm_seat_activated_layers(lm, s);
            helpers[n_helpers] = s;
            helper_score[n_helpers] = board_cnt * 100000 + active_b * 1000 + (lay > 999 ? 999 : lay);
            n_helpers++;
        }
    }
    if (n_leakers == 0 || n_helpers == 0) return false;

    for (int32_t i = 0; i < n_helpers; i++) {
        int32_t best = i;
        for (int32_t j = i + 1; j < n_helpers; j++) {
            if (helper_score[j] > helper_score[best]) best = j;
        }
        if (best != i) {
            int32_t ts = helpers[i]; helpers[i] = helpers[best]; helpers[best] = ts;
            int32_t sc = helper_score[i]; helper_score[i] = helper_score[best]; helper_score[best] = sc;
        }
    }

    enum { UNITE_MAX_ESC = 64 };
    ShSpawnEntry *esc = (ShSpawnEntry *)calloc((size_t)UNITE_MAX_ESC, sizeof(ShSpawnEntry));
    int32_t n_esc = 0;
    if (!esc) return false;

    for (int32_t s = 0; s < lm->match.num_players && n_esc < UNITE_MAX_ESC; s++) {
        if ((leaker_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
        const ShBattle *sb = lm->battles[s];
        if (!sb) continue;
        for (int32_t ui = 0; ui < sb->unit_count && n_esc < UNITE_MAX_ESC; ui++) {
            const ShUnit *u = &sb->units[ui];
            if (u->side != SH_SIDE_ENEMY || u->alive || !u->removed || !u->counted || u->hp <= 0.0) continue;
            ShSpawnEntry *se = &esc[n_esc];
            memset(se, 0, sizeof(*se));
            se->time = 1.0 + (double)n_esc * 0.7;
            /* Tag source leaker seat in player_idx so surviving enemies bill the exact leaker */
            se->player_idx = s;
            se->def_id = u->def_id;
            se->x = (double)SH_BOARD_C1;
            se->y = (double)((n_esc % 2 == 0) ? 9 : 12);
            se->motion = u->motion;
            se->is_boss = u->is_boss;
            se->precounted = true;
            se->block_weight = u->block_weight > 0 ? u->block_weight : 1;
            se->lpr = u->lpr > 0 ? u->lpr : 1;
            se->base = *sh_unit_base_ro(sb, u);
            se->profile = *sh_unit_profile_ro(sb, u);
            se->hit_area = u->hit_area;
            se->route.allow_diagonal = (u->motion == SH_MOTION_FLY);
            se->route.leg_count = 1;
            se->route.legs[0].type = SH_LEG_MOVE;
            se->route.legs[0].r = SH_BOARD_R0;
            se->route.legs[0].c = SH_BOARD_C0;
            lm->unite_total_leaked_by_seat[s]++;
            lm->seats[s].unite_left++;
            n_esc++;
        }
    }
    if (n_esc == 0) { free(esc); return false; }

    if (lm->unite_battle) { sh_battle_destroy(lm->unite_battle); lm->unite_battle = NULL; }
    if (!lm->unite_bus) {
        lm->unite_bus = (ShHookBus *)calloc(1u, sizeof(ShHookBus));
        if (lm->unite_bus) sh_hooks_init(lm->unite_bus);
    }
    if (!lm->unite_kits)    lm->unite_kits    = sh_kit_runtime_create();
    if (!lm->unite_enemies) lm->unite_enemies = (ShEnemyFullCtx *)calloc(1u, sizeof(ShEnemyFullCtx));
    if (!lm->unite_systems) lm->unite_systems = (ShCombatSystemsCtx *)calloc(1u, sizeof(ShCombatSystemsCtx));
    if (!lm->unite_events)  lm->unite_events  = (ShEventRing *)calloc(1u, sizeof(ShEventRing));
    if (!lm->unite_vis)     lm->unite_vis     = calloc(1u, sizeof(LmSeatVisCache));
    if (lm->unite_events) sh_ev_ring_init(lm->unite_events);
    if (lm->unite_vis) memset(lm->unite_vis, 0, sizeof(LmSeatVisCache));

    ShBattleConfig bcfg;
    sh_battle_config_default(&bcfg);
    bcfg.seed = (lm->match_seed ^ ((uint32_t)lm->round * UINT32_C(1103515245)) ^ UINT32_C(0x554E4954)) | 1u;
    bcfg.kind = SH_BATTLE_UNITE;
    bcfg.rect = (ShRect){ 9, 12, 0, 10 };
    double real_limit_s = round_combat_limit_real_sec(lm->round);
    bcfg.time_limit = real_limit_s * 2.0;

    ShBattle *ub = sh_battle_create(&bcfg);
    if (!ub) { free(esc); return false; }
    sh_battle_reserve(ub, 96, 16, 32, 32);
    if (lm->unite_bus) {
        sh_hooks_reset(lm->unite_bus);
        sh_battle_attach_hooks(ub, lm->unite_bus);
        if (lm->unite_events) {
            sh_hooks_on(lm->unite_bus, SH_HOOK_DEPLOY,        lm_ev_on_deploy,        lm->unite_events, -10000, -1, false);
            sh_hooks_on(lm->unite_bus, SH_HOOK_BEFORE_ATTACK, lm_ev_on_before_attack, lm->unite_events, -10000, -1, false);
            sh_hooks_on(lm->unite_bus, SH_HOOK_DAMAGED,       lm_ev_on_damaged,       lm->unite_events, -10000, -1, false);
            sh_hooks_on(lm->unite_bus, SH_HOOK_HEAL,          lm_ev_on_heal,          lm->unite_events, -10000, -1, false);
            sh_hooks_on(lm->unite_bus, SH_HOOK_SKILL_START,   lm_ev_on_skill_start,   lm->unite_events, -10000, -1, false);
            sh_hooks_on(lm->unite_bus, SH_HOOK_SKILL_END,     lm_ev_on_skill_end,     lm->unite_events, -10000, -1, false);
            sh_hooks_on(lm->unite_bus, SH_HOOK_DEATH,         lm_ev_on_death,         lm->unite_events, -10000, -1, false);
            sh_hooks_on(lm->unite_bus, SH_HOOK_ENEMY_LEAK,    lm_ev_on_leak,          lm->unite_events, -10000, -1, false);
        }
    }
    const ShGrid *grid = get_active_grid(lm);
    if (grid) sh_battle_attach_shared_grid(ub, grid);
    if (lm->unite_enemies) (void)sh_enemies_full_init(lm->unite_enemies, ub, lm->data_store);
    if (lm->unite_kits && lm->unite_bus) {
        sh_kit_runtime_reset(lm->unite_kits);
        sh_kit_runtime_install(lm->unite_kits, ub, lm->unite_bus, lm->opkit_registry);
    }

    ShCombatSystemsSpec *cspec = (ShCombatSystemsSpec *)calloc(1u, sizeof(ShCombatSystemsSpec));
    if (cspec) {
        sh_combat_systems_spec_init(cspec);
        cspec->ctx = lm->unite_systems;
    }

    int32_t max_h = n_helpers < 2 ? n_helpers : 2;
    uint32_t hmask = 0u;
    for (int32_t hi = 0; hi < max_h; hi++) {
        int32_t hs = helpers[hi];
        hmask |= (UINT32_C(1) << (uint32_t)hs);
        sh_battle_add_player(ub, (int32_t)lm->match.players[hs].player_id, hi, false, true);
        if (cspec && hi < 2) {
            ShCsysPlayerSpec *ps = &cspec->players[hi];
            char bnd_tmp[32];
            const char *bstr = resolve_band_id_str(lm, hs, bnd_tmp);
            if (bstr) copy_str_bounded(ps->band_id, sizeof(ps->band_id), bstr);
            ps->is_standard_mode = (parse_difficulty_idx(lm->difficulty) == 0);
            ps->disable_in_battle_layers = true;
            if (lm->rules_rt && lm->rules_catalog) {
                const ShRulesSeatState *rst = &lm->rules_rt->seats[hs];
                int32_t rnb = lm->rules_catalog->bond_count < SH_RULES_MAX_BONDS ? lm->rules_catalog->bond_count : SH_RULES_MAX_BONDS;
                for (int32_t rbi = 0; rbi < rnb; rbi++) {
                    int32_t fbid = sh_bonds_full_id_from_name(lm->rules_catalog->bonds[rbi].bond_id);
                    if (fbid < 0 || fbid >= SH_FBOND_COUNT) continue;
                    ps->bonds[fbid].active = (rst->bond_active_mask & (UINT32_C(1) << (uint32_t)rbi)) != 0u;
                    ps->bonds[fbid].count = rst->bond_counts[rbi];
                    ps->bonds[fbid].tier = rst->bond_tiers[rbi];
                    ps->bonds[fbid].layers = rst->layers[rbi];
                    ps->bonds[fbid].temp_layers = rst->temp_layers[rbi];
                }
            }
        }
        spawn_player_board_into_battle_ex(lm, hs, ub, lm->unite_kits, cspec, hi, 'U');
    }
    if (cspec && lm->unite_systems) {
        (void)sh_combat_systems_full_attach(ub, lm->data_store, cspec);
    }
    free(cspec);

    for (int32_t ei = 0; ei < n_esc; ei++) {
        sh_battle_add_spawn(ub, &esc[ei]);
    }
    free(esc);

    sh_battle_start(ub);
    lm->unite_battle = ub;
    lm->unite_active = true;
    lm->unite_helper_mask = hmask;
    lm->unite_leaker_mask = leaker_mask;
    lm->unite_last_snap_tick = -999999;
    lm->unite_engaged_mask = 0u;
    if (lm->unite_vis) ((LmSeatVisCache *)lm->unite_vis)->emitted_unit_count = ub->unit_count;

    lm->phase = SH_PHASE_UNITE;
    lm->match.phase = (uint32_t)SH_PHASE_UNITE;
    lm->phase_started_ms = now_ms;
    int32_t spd_mult = lm->combat_speed > 0 ? lm->combat_speed : 1;
    lm->phase_deadline_ms = now_ms + (int64_t)((real_limit_s * 1000.0) / (double)spd_mult);
    lm->last_tick_ms = now_ms;
    lm->combat_accum_ms = 0.0;
    lm->b_start_pending = true;
    lm->dirty_public = true;
    lm->seq++;
    return true;
}

static void finish_unite_phase(ShLiveMatch *lm, int64_t now_ms) {
    ShBattle *ub = lm->unite_battle;
    lm->has_unite_result = true;
    lm->unite_result_helper_mask = lm->unite_helper_mask;
    lm->unite_result_leaker_mask = lm->unite_leaker_mask;
    lm->unite_result_through = 0;
    for (int32_t s = 0; s < SH_MAX_PLAYER_CAPACITY; s++) {
        lm->unite_result_losses[s] = 0;
        lm->seats[s].unite_left = 0;
    }
    if (ub) {
        /* Credit kills to first helper */
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (lm->unite_helper_mask & (UINT32_C(1) << (uint32_t)s)) {
                lm->seats[s].total_kills += ub->killed;
                break;
            }
        }
        /* Surviving or re-leaked enemies bill their original leaker seat */
        for (int32_t ui = 0; ui < ub->unit_count; ui++) {
            const ShUnit *u = &ub->units[ui];
            if (u->side != SH_SIDE_ENEMY) continue;
            bool escaped_again = (!u->alive && u->removed && u->counted && u->hp > 0.0) ||
                                 (u->alive && u->hp > 0.0);
            if (!escaped_again) continue;
            int32_t src_seat = -1;
            int32_t sidx = u->spawn_seq - 1;
            if (sidx >= 0 && sidx < ub->spawn_count) src_seat = ub->spawns[sidx].player_idx;
            if (src_seat >= 0 && src_seat < lm->match.num_players) {
                int32_t lpr = u->lpr > 0 ? u->lpr : 1;
                lm->unite_result_losses[src_seat] += lpr;
                lm->unite_result_through++;
            }
        }
        /* Any unspawned enemies left due to timeout also bill their leaker */
        for (int32_t si = 0; si < ub->spawn_count; si++) {
            if (!ub->spawns[si].spawned) {
                int32_t src_seat = ub->spawns[si].player_idx;
                if (src_seat >= 0 && src_seat < lm->match.num_players) {
                    int32_t lpr = ub->spawns[si].lpr > 0 ? ub->spawns[si].lpr : 1;
                    lm->unite_result_losses[src_seat] += lpr;
                    lm->unite_result_through++;
                }
            }
        }
    }
    lm->unite_active = false;
    enter_phase(lm, SH_PHASE_SETTLE, now_ms);
}

static void step_unite_phase(ShLiveMatch *lm, int64_t now_ms,
                             ShMatchEmitFn emit_fn, void *emit_ctx) {
    ShBattle *ub = lm->unite_battle;
    if (!ub) { finish_unite_phase(lm, now_ms); return; }

    int64_t dt_ms = now_ms - lm->last_tick_ms;
    if (dt_ms < 0) dt_ms = 0;
    lm->last_tick_ms = now_ms;
    double eff_speed = (double)lm->combat_speed * (lm->data_store ? 2.0 : 1.0);
    lm->combat_accum_ms += (double)dt_ms * eff_speed;
    const double tick_ms = 1000.0 * SH_TICK;
    int32_t total_ticks = (int32_t)floor(lm->combat_accum_ms / tick_ms);
    if (total_ticks > 0) {
        lm->combat_accum_ms -= (double)total_ticks * tick_ms;
        if (lm->cfg.max_ticks_per_step > 0 && total_ticks > lm->cfg.max_ticks_per_step) {
            total_ticks = lm->cfg.max_ticks_per_step;
        }
        sh_battle_advance(ub, total_ticks);
    }

    /* Update live uniteLeft per leaker seat */
    int32_t standing[SH_MAX_PLAYER_CAPACITY];
    memset(standing, 0, sizeof(standing));
    for (int32_t si = 0; si < ub->spawn_count; si++) {
        if (!ub->spawns[si].spawned) {
            int32_t src = ub->spawns[si].player_idx;
            if (src >= 0 && src < lm->match.num_players) standing[src]++;
        }
    }
    for (int32_t ui = 0; ui < ub->unit_count; ui++) {
        const ShUnit *u = &ub->units[ui];
        if (u->side != SH_SIDE_ENEMY) continue;
        bool still_in = (u->alive && u->hp > 0.0) || (!u->alive && u->removed && u->counted && u->hp > 0.0);
        if (!still_in) continue;
        int32_t sidx = u->spawn_seq - 1;
        if (sidx >= 0 && sidx < ub->spawn_count) {
            int32_t src = ub->spawns[sidx].player_idx;
            if (src >= 0 && src < lm->match.num_players) standing[src]++;
        }
    }
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if ((lm->unite_leaker_mask & (UINT32_C(1) << (uint32_t)s)) != 0u &&
            lm->seats[s].unite_left != standing[s]) {
            lm->seats[s].unite_left = standing[s];
            lm->dirty_public = true;
        }
    }

    bool force_final = ub->finished || (lm->phase_deadline_ms > 0 && now_ms >= lm->phase_deadline_ms);
    if (force_final && !ub->finished) {
        ub->finished = true;
        ub->reason = SH_END_TIMEOUT;
    }

    if (emit_fn && ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) {
        LmSeatVisCache *uvc = (LmSeatVisCache *)lm->unite_vis;
        int32_t first_helper = 0;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->unite_helper_mask & (UINT32_C(1) << (uint32_t)s)) != 0u) { first_helper = s; break; }
        }
        if (uvc && ub->unit_count > uvc->emitted_unit_count) {
            size_t sp_len = emit_spawn_events_json(lm, first_helper, ub, uvc->emitted_unit_count,
                                                   "u", lm->emit_buf, lm->emit_buf_cap);
            if (sp_len >= lm->emit_buf_cap && ensure_emit_buf(lm, sp_len + 1u)) {
                sp_len = emit_spawn_events_json(lm, first_helper, ub, uvc->emitted_unit_count,
                                                "u", lm->emit_buf, lm->emit_buf_cap);
            }
            uvc->emitted_unit_count = ub->unit_count;
            if (sp_len > 0u && sp_len < lm->emit_buf_cap) {
                emit_fn(emit_ctx, SH_EMIT_ALL, "b.ev", lm->emit_buf, sp_len);
            }
        }
        if (force_final || ub->tick_count - lm->unite_last_snap_tick >= lm->wire.snapshot_every) {
            size_t slen = sh_wire_emit_snap(ub, "u", lm->emit_buf, lm->emit_buf_cap);
            if (slen >= lm->emit_buf_cap && ensure_emit_buf(lm, slen + 1u)) {
                slen = sh_wire_emit_snap(ub, "u", lm->emit_buf, lm->emit_buf_cap);
            }
            if (slen > 0u && slen < lm->emit_buf_cap) {
                emit_fn(emit_ctx, SH_EMIT_ALL, "b.snap", lm->emit_buf, slen);
                lm->unite_last_snap_tick = ub->tick_count;
            }
        }
        if (uvc && lm->unite_events) {
            lm_battle_vis_diff(ub, uvc, lm->unite_events);
        }
        if (lm->unite_events && lm->unite_events->count > 0u) {
            size_t elen = sh_wire_emit_events(lm->unite_events, "u", ub->time,
                                              lm->emit_buf, lm->emit_buf_cap);
            if (elen >= lm->emit_buf_cap && ensure_emit_buf(lm, elen + 1u)) {
                elen = sh_wire_emit_events(lm->unite_events, "u", ub->time,
                                           lm->emit_buf, lm->emit_buf_cap);
            }
            if (elen > 0u && elen < lm->emit_buf_cap) {
                emit_fn(emit_ctx, SH_EMIT_ALL, "b.ev", lm->emit_buf, elen);
            }
        }
        if (force_final || sh_wire_tracker_poll_damage(&lm->wire, now_ms)) {
            emit_match_damage_frame(lm, force_final, emit_fn, emit_ctx);
        }
    }

    if (force_final) {
        finish_unite_phase(lm, now_ms);
    }
}

static void execute_round_start(ShLiveMatch *lm, int64_t now_ms) {
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) {
            if (lm->rules_rt) {
                sh_match_rules_dispatch_eliminated(lm->rules_rt, s, SH_RHOOK_ROUND_START);
            }
            continue;
        }
        ShMatchPlayer *p = &lm->match.players[s];
        if (lm->rules_rt) {
            ShRuleEvent rsev;
            memset(&rsev, 0, sizeof(rsev));
            rsev.round = lm->round;
            sh_match_rules_dispatch(lm->rules_rt, s, SH_RHOOK_ROUND_START, &rsev);
        }
        if (lm->data_store) {
            /* Official Stronghold Protocol economy: R1=4, R2+=min(3+r,12) + pending_funds, upgradePrice -1/round */
            if (lm->round > 1 && p->upgrade_price > 0) {
                p->upgrade_price--;
            }
            if (lm->round == 1) {
                p->gold = 0;
            }
            int32_t income = official_round_income(lm->round);
            int32_t pending = 0;
            if (lm->rules_rt) {
                pending = lm->rules_rt->seats[s].pending_funds;
                lm->rules_rt->seats[s].pending_funds = 0;
                ShRuleEvent iev;
                memset(&iev, 0, sizeof(iev));
                iev.round = lm->round;
                iev.income = income;
                sh_match_rules_dispatch(lm->rules_rt, s, SH_RHOOK_INCOME, &iev);
                income = iev.income;
            }
            if (income > 0) p->gold += income;
            if (pending > 0) p->gold += pending;
        } else if (lm->round > 1) {
            int32_t income = sh_match_calc_round_income(&lm->match, s);
            if (lm->rules_rt) {
                ShRuleEvent iev;
                memset(&iev, 0, sizeof(iev));
                iev.round = lm->round;
                iev.income = income;
                sh_match_rules_dispatch(lm->rules_rt, s, SH_RHOOK_INCOME, &iev);
                income = iev.income;
            }
            p->gold += income;
        }
        p->ready = 0;
        sh_match_shop_refresh(&lm->match, s, p->shop_frozen != 0, true);
        lm_inject_diy_into_shop(lm, s);
        if (lm->rules_rt) {
            ShRuleEvent pev;
            memset(&pev, 0, sizeof(pev));
            pev.round = lm->round;
            sh_match_rules_dispatch(lm->rules_rt, s, SH_RHOOK_PREP_START, &pev);
            sh_band_begin_command_prep(lm->rules_rt, s);
        }
        sync_seat_bonds(lm, s);
    }
    if (lm->data_store && ((lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active)) {
        lm_build_boss_pairs(lm);
    }
    if (lm->data_store && lm->rules_rt && live_is_sp_round(lm, lm->round)) {
        enter_phase(lm, SH_PHASE_SP_DRAFT, now_ms);
        if (lm->rules_rt->sp.active) return;
    }
    enter_phase(lm, SH_PHASE_PREP, now_ms);
}

/* Official Stronghold Protocol Coop Unite (联防) Defense:
 * When >= 1 alive seat leaks on a normal round and >= 1 alive teammate cleared cleanly,
 * up to 2 best perfect helpers intercept the escaped enemies (at full HP, disable_in_battle_layers=true)
 * before LP is deducted from the leaking seats. */
static void run_coop_unite_rescue(ShLiveMatch *lm,
                                  int32_t seat_leaks[SH_MAX_PLAYER_CAPACITY],
                                  const int32_t seat_alive_ops[SH_MAX_PLAYER_CAPACITY]) {
    if (!lm || !lm->data_store || lm->match.num_players < 2) return;

    int32_t helpers[SH_MAX_PLAYER_CAPACITY];
    int32_t helper_score[SH_MAX_PLAYER_CAPACITY];
    int32_t n_helpers = 0;
    int32_t n_leakers = 0;

    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        if (seat_leaks[s] > 0) {
            n_leakers++;
        } else if (seat_alive_ops[s] > 0) {
            const ShMatchPlayer *mp = &lm->match.players[s];
            int32_t board_cnt = count_board_units_p(mp);
            int32_t active_b = __builtin_popcount(mp->bond_active_mask);
            int32_t lay = 0;
            if (lm->rules_rt && lm->rules_catalog) {
                for (int32_t rbi = 0; rbi < lm->rules_catalog->bond_count && rbi < SH_RULES_MAX_BONDS; rbi++) {
                    if (lm->rules_rt->seats[s].bond_active_mask & (UINT32_C(1) << (uint32_t)rbi)) {
                        lay += lm->rules_rt->seats[s].layers[rbi];
                    }
                }
            }
            helpers[n_helpers] = s;
            helper_score[n_helpers] = board_cnt * 100000 + active_b * 1000 + (lay > 999 ? 999 : lay);
            n_helpers++;
        }
    }
    if (n_leakers == 0 || n_helpers == 0) return;

    /* Sort helpers descending by score (selection sort; <= SH_MAX_PLAYER_CAPACITY) */
    for (int32_t i = 0; i < n_helpers; i++) {
        int32_t best = i;
        for (int32_t j = i + 1; j < n_helpers; j++) {
            if (helper_score[j] > helper_score[best]) best = j;
        }
        if (best != i) {
            int32_t ts = helpers[i]; helpers[i] = helpers[best]; helpers[best] = ts;
            int32_t sc = helper_score[i]; helper_score[i] = helper_score[best]; helper_score[best] = sc;
        }
    }

    /* Snapshot escaped enemies from all leaking seats */
    enum { UNITE_MAX_ESC = 64 };
    ShSpawnEntry *esc = (ShSpawnEntry *)calloc((size_t)UNITE_MAX_ESC, sizeof(ShSpawnEntry));
    int32_t esc_seat[UNITE_MAX_ESC];
    int32_t n_esc = 0;
    if (!esc) return;

    for (int32_t s = 0; s < lm->match.num_players && n_esc < UNITE_MAX_ESC; s++) {
        if (!seat_alive(lm, s) || seat_leaks[s] <= 0) continue;
        const ShBattle *sb = lm->battles[s];
        if (!sb) continue;
        for (int32_t ui = 0; ui < sb->unit_count && n_esc < UNITE_MAX_ESC; ui++) {
            const ShUnit *u = &sb->units[ui];
            if (u->side != SH_SIDE_ENEMY || u->alive || !u->removed || !u->counted || u->hp <= 0.0) continue;
            ShSpawnEntry *se = &esc[n_esc];
            memset(se, 0, sizeof(*se));
            se->time = 1.0 + (double)n_esc * 0.7;
            se->player_idx = 0;
            se->def_id = u->def_id;
            se->x = (double)SH_BOARD_C1;
            se->y = (double)((n_esc % 2 == 0) ? 9 : 12);
            se->motion = u->motion;
            se->is_boss = u->is_boss;
            se->precounted = true;
            se->block_weight = u->block_weight > 0 ? u->block_weight : 1;
            se->lpr = u->lpr > 0 ? u->lpr : 1;
            se->base = *sh_unit_base_ro(sb, u);
            se->profile = *sh_unit_profile_ro(sb, u);
            se->hit_area = u->hit_area;
            se->route.allow_diagonal = (u->motion == SH_MOTION_FLY);
            se->route.leg_count = 1;
            se->route.legs[0].type = SH_LEG_MOVE;
            se->route.legs[0].r = SH_BOARD_R0;
            se->route.legs[0].c = SH_BOARD_C0;
            esc_seat[n_esc] = s;
            n_esc++;
        }
    }
    if (n_esc == 0) {
        free(esc);
        return;
    }

    const ShGrid *grid = get_active_grid(lm);
    ShCombatSystemsSpec *cspec = (ShCombatSystemsSpec *)calloc(1u, sizeof(ShCombatSystemsSpec));
    if (!cspec) {
        free(esc);
        return;
    }

    int32_t max_h = n_helpers < 2 ? n_helpers : 2;
    for (int32_t hi = 0; hi < max_h && n_esc > 0; hi++) {
        int32_t hs = helpers[hi];
        /* Tear down helper's completed normal battle before reusing its combat storage */
        teardown_seat_battle(lm, hs);

        ShBattleConfig bcfg;
        sh_battle_config_default(&bcfg);
        bcfg.seed = (lm->match_seed ^ ((uint32_t)lm->round * UINT32_C(1103515245)) ^ (uint32_t)(hs + 77)) | 1u;
        bcfg.kind = SH_BATTLE_UNITE;
        bcfg.rect = (ShRect){ 9, 12, 0, 10 };
        bcfg.time_limit = 120.0;

        ShBattle *ub = sh_battle_create(&bcfg);
        if (!ub) break;
        sh_battle_reserve(ub, 96, 16, 32, 32);

        if (lm->battle_buses[hs]) {
            sh_hooks_reset(lm->battle_buses[hs]);
            sh_battle_attach_hooks(ub, lm->battle_buses[hs]);
            lm_install_display_event_hooks(lm, hs);
        }
        if (grid) sh_battle_attach_shared_grid(ub, grid);
        sh_battle_add_player(ub, (int32_t)lm->match.players[hs].player_id, 0, false, true);

        if (lm->battle_enemies[hs]) {
            (void)sh_enemies_full_init(lm->battle_enemies[hs], ub, lm->data_store);
        }
        if (lm->battle_kits[hs] && lm->battle_buses[hs]) {
            sh_kit_runtime_reset(lm->battle_kits[hs]);
            sh_kit_runtime_install(lm->battle_kits[hs], ub, lm->battle_buses[hs], lm->opkit_registry);
        }

        sh_combat_systems_spec_init(cspec);
        cspec->ctx = lm->battle_systems[hs];
        ShCsysPlayerSpec *ps = &cspec->players[0];
        char bnd_tmp[32];
        const char *bstr = resolve_band_id_str(lm, hs, bnd_tmp);
        if (bstr) copy_str_bounded(ps->band_id, sizeof(ps->band_id), bstr);
        ps->is_standard_mode = (parse_difficulty_idx(lm->difficulty) == 0);
        ps->disable_in_battle_layers = true;
        if (lm->rules_rt && lm->rules_catalog) {
            const ShRulesSeatState *rst = &lm->rules_rt->seats[hs];
            int32_t rnb = lm->rules_catalog->bond_count < SH_RULES_MAX_BONDS ? lm->rules_catalog->bond_count : SH_RULES_MAX_BONDS;
            for (int32_t rbi = 0; rbi < rnb; rbi++) {
                const char *bname = lm->rules_catalog->bonds[rbi].bond_id;
                int32_t fbid = sh_bonds_full_id_from_name(bname);
                if (fbid < 0 || fbid >= SH_FBOND_COUNT) continue;
                ps->bonds[fbid].active = (rst->bond_active_mask & (UINT32_C(1) << (uint32_t)rbi)) != 0u;
                ps->bonds[fbid].count = rst->bond_counts[rbi];
                ps->bonds[fbid].tier = rst->bond_tiers[rbi];
                ps->bonds[fbid].layers = rst->layers[rbi];
                ps->bonds[fbid].temp_layers = rst->temp_layers[rbi];
            }
        }

        spawn_player_board_into_battle(lm, hs, ub, lm->battle_kits[hs], cspec);
        if (lm->battle_systems[hs]) {
            (void)sh_combat_systems_full_attach(ub, lm->data_store, cspec);
        }
        for (int32_t ei = 0; ei < n_esc; ei++) {
            esc[ei].time = 1.0 + (double)ei * 0.7;
            sh_battle_add_spawn(ub, &esc[ei]);
        }

        lm->battles[hs] = ub;
        sh_battle_start(ub);
        int32_t max_ticks = (int32_t)ceil(bcfg.time_limit / SH_TICK) + 30;
        for (int32_t t = 0; t < max_ticks && !ub->finished; t += 30) {
            sh_battle_advance(ub, 30);
        }

        /* Collect surviving/re-leaked enemies for next helper or final LP accounting */
        ShSpawnEntry *esc_next = (ShSpawnEntry *)calloc((size_t)UNITE_MAX_ESC, sizeof(ShSpawnEntry));
        int32_t esc_seat_next[UNITE_MAX_ESC];
        int32_t next_esc = 0;
        if (esc_next) {
            for (int32_t ui = 0; ui < ub->unit_count; ui++) {
                const ShUnit *u = &ub->units[ui];
                if (u->side != SH_SIDE_ENEMY) continue;
                bool escaped_again = (!u->alive && u->removed && u->counted && u->hp > 0.0) || (u->alive && u->hp > 0.0);
                if (!escaped_again) continue;
                int32_t idx = u->spawn_seq - 1;
                if (idx >= 0 && idx < n_esc && next_esc < UNITE_MAX_ESC) {
                    esc_next[next_esc] = esc[idx];
                    esc_seat_next[next_esc] = esc_seat[idx];
                    next_esc++;
                }
            }
            if (next_esc > 0) {
                memcpy(esc, esc_next, (size_t)next_esc * sizeof(ShSpawnEntry));
                memcpy(esc_seat, esc_seat_next, (size_t)next_esc * sizeof(int32_t));
            }
            free(esc_next);
        }
        lm->seats[hs].total_kills += ub->killed;

        teardown_seat_battle(lm, hs);
        if (lm->battle_kits[hs]) sh_kit_runtime_reset(lm->battle_kits[hs]);

        n_esc = next_esc;
    }

    /* Recompute leaking seats' remaining LP loss from unrescued escaped enemies */
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (seat_alive(lm, s) && seat_leaks[s] > 0) seat_leaks[s] = 0;
    }
    for (int32_t ei = 0; ei < n_esc; ei++) {
        int32_t os = esc_seat[ei];
        if (os >= 0 && os < lm->match.num_players) {
            seat_leaks[os] += (esc[ei].lpr > 0 ? esc[ei].lpr : 1);
        }
    }

    free(cspec);
    free(esc);
}

static void lm_finish_settle_transition(ShLiveMatch *lm, int64_t now_ms) {
    bool is_boss_round = (lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active;
    if (lm->data_store && lm->cfg.team_lp <= 0 && !is_boss_round) {
        sync_team_lp_from_seats(lm);
    }

    int32_t alive = count_alive_seats(lm);
    bool boss_survived = (lm->data_store != NULL && is_boss_round && lm->shared_boss_hp > 0.0);
    bool defeated = (lm->team_lp <= 0) || (alive == 0) || boss_survived;
    if (!defeated) {
        lm->rounds_passed = lm->round;
    }

    /* Boss round settlement: check Hidden Core unlock via sh_hidden_core_check_eligible */
    if (!defeated && lm->rules_rt && lm->boss_round > 0 && lm->round == lm->boss_round && !lm->hidden_core_active) {
        ShHiddenCore *hc = &lm->rules_rt->hidden_core;
        hc->team_lp = lm->team_lp;
        int32_t layer_sum = hc->frozen_layer_sum;
        int32_t live_layers = 0;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (!seat_alive(lm, s)) continue;
            live_layers += lm_seat_activated_layers(lm, s);
        }
        if (live_layers > layer_sum) {
            layer_sum = live_layers;
            hc->frozen_layer_sum = layer_sum;
        }
        if (sh_hidden_core_check_eligible(hc, layer_sum, lm->team_lp, alive) &&
            sh_hidden_core_on_final_assault_win(hc, lm->rules_rt)) {
            lm->hidden_core_unlocked = true;
            lm->hidden_core_active = true;
            lm->max_rounds = lm->round + 1;
            lm->hidden_round = lm->round + 1;
            if (lm->hidden_boss_id[0] == '\0' && hc->hidden_boss_id[0] != '\0') {
                copy_str_bounded(lm->hidden_boss_id, sizeof(lm->hidden_boss_id), hc->hidden_boss_id);
            }
            if (hc->pool.max_hp > 0.0) {
                lm->shared_boss_max_hp = hc->pool.max_hp;
                lm->shared_boss_hp = hc->pool.hp;
            }
            lm->round++;
            lm->match.round = lm->round;
            enter_phase(lm, SH_PHASE_ROUND_START, now_ms);
            return;
        }
    }

    if (defeated) {
        lm->victory = false;
        enter_phase(lm, SH_PHASE_RESULT, now_ms);
    } else if (lm->round >= lm->max_rounds) {
        if (lm->hidden_core_active) {
            lm->hidden_core_cleared = true;
            if (lm->rules_rt) lm->rules_rt->hidden_core.hidden_won = true;
        }
        lm->victory = true;
        enter_phase(lm, SH_PHASE_RESULT, now_ms);
    } else {
        lm->round++;
        lm->match.round = lm->round;
        enter_phase(lm, SH_PHASE_ROUND_START, now_ms);
    }
}

static void execute_settle(ShLiveMatch *lm, int64_t now_ms) {
    bool is_boss_round = (lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active;
    int32_t lp_cap = (lm->data_store && lm->data_store->config.lp_cap_per_round > 0)
                         ? lm->data_store->config.lp_cap_per_round
                         : 0;
    int32_t total_round_leaks = 0;
    int32_t seat_leaks[SH_MAX_PLAYER_CAPACITY];
    int32_t seat_alive_ops[SH_MAX_PLAYER_CAPACITY];
    memset(seat_leaks, 0, sizeof(seat_leaks));
    memset(seat_alive_ops, 0, sizeof(seat_alive_ops));

    /* Pass 1: Collect normal/boss battle results, final operator damage ledger & in-battle bond layers */
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        ShLiveSeat *ls = &lm->seats[s];
        ShBattle *b = lm_battle_of_seat(lm, s);

        int32_t leaks = 0;
        int32_t killed = 0;
        int32_t alive_ops_end = 0;
        if (b) {
            if (is_boss_round) {
                lm_record_final_damage(lm, s, b, lm->hidden_core_active);
            }
            if (lm->battles[s] == b) {
                ShBattleResult res = sh_battle_result(b);
                ls->last_result = res;
                killed = res.killed;
                leaks = (b->player_count > 0 && b->players[0].leak_lpr > 0)
                            ? b->players[0].leak_lpr
                            : res.leaked_count;
                if (res.total_ally_dmg > 0.0) {
                    ls->total_dmg_dealt += res.total_ally_dmg;
                }
                if (b->player_count > 0 && b->players[0].boss_dmg > 0.0 && ls->total_boss_dmg == 0.0) {
                    ls->total_boss_dmg += b->players[0].boss_dmg;
                }
            }
            for (int32_t ai = 0; ai < b->ally_count; ai++) {
                const ShUnit *au = &b->units[b->ally_slots[ai]];
                if (au->alive && au->kind == SH_KIND_OP) alive_ops_end++;
            }
        }

        /* Sync any in-battle bond layer gains from ShCombatSystemsCtx back into rules runtime */
        if (lm->rules_rt && lm->rules_catalog && lm->battle_systems[s] && lm->battle_systems[s]->active) {
            const ShPlayerCombatRuntime *pcr = &lm->battle_systems[s]->players[0];
            for (int32_t fbi = 0; fbi < (int32_t)SH_FBOND_COUNT; fbi++) {
                const char *bname = sh_bonds_full_name_from_id((ShFullBondId)fbi);
                int32_t rbi = bname ? sh_rules_find_bond(lm->rules_catalog, bname) : -1;
                if (rbi >= 0 && rbi < SH_RULES_MAX_BONDS) {
                    if (pcr->bonds[fbi].layers > lm->rules_rt->seats[s].layers[rbi]) {
                        lm->rules_rt->seats[s].layers[rbi] = pcr->bonds[fbi].layers;
                    }
                    lm->rules_rt->seats[s].temp_layers[rbi] = 0;
                }
            }
        }

        ls->total_kills += killed;
        seat_leaks[s] = leaks;
        seat_alive_ops[s] = alive_ops_end;
    }

    /* Pass 2: Apply live UNITE results (if live UNITE ran) or fallback synchronous rescue */
    int32_t pre_unite_leaks[SH_MAX_PLAYER_CAPACITY];
    memcpy(pre_unite_leaks, seat_leaks, sizeof(pre_unite_leaks));
    if (!is_boss_round && lm->has_unite_result) {
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((lm->unite_result_leaker_mask & (UINT32_C(1) << (uint32_t)s)) != 0u) {
                seat_leaks[s] = lm->unite_result_losses[s];
            }
        }
    } else if (lm->data_store && !is_boss_round && lm->match.num_players >= 2) {
        run_coop_unite_rescue(lm, seat_leaks, seat_alive_ops);
    }

    /* Snapshot eligible revival donors BEFORE deducting LP? No: official rule checks LP >= 11 AFTER this round's loss,
     * while donor eligibility set is every teammate still in the match as SETTLE opens. */
    lm->revival_donor_mask = 0u;
    if (!is_boss_round && lm_revival_enabled(lm)) {
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (seat_alive(lm, s)) lm->revival_donor_mask |= (UINT32_C(1) << (uint32_t)s);
        }
    }

    /* Pass 3: Apply final LP loss, streaks, and BATTLE_RESULT rule hooks */
    uint32_t hit_zero_mask = 0u;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        ShMatchPlayer *p = &lm->match.players[s];
        ShLiveSeat *ls = &lm->seats[s];

        int32_t leaks = seat_leaks[s];
        ls->total_leaks += leaks;
        int32_t lp_loss = leaks;
        if (!is_boss_round && lp_cap > 0 && lp_loss > lp_cap) {
            lp_loss = lp_cap;
        }
        total_round_leaks += lp_loss;

        if (lp_loss > 0) {
            p->hp -= lp_loss;
            if (p->hp < 0) p->hp = 0;
            ls->lp_lost += lp_loss;
            p->win_streak = 0;
            p->lose_streak++;
            ls->rounds_lost++;
            if (p->hp <= 0) {
                hit_zero_mask |= (UINT32_C(1) << (uint32_t)s);
            }
        } else if (pre_unite_leaks[s] > 0) {
            /* Leaked on own field (rescued by UNITE): no LP lost, but breaks perfect win streak */
            p->win_streak = 0;
            p->lose_streak = 0;
            ls->rounds_won++;
        } else {
            p->lose_streak = 0;
            p->win_streak++;
            ls->rounds_won++;
            ls->perfect_rounds++;
        }

        if (lm->rules_rt && p->hp > 0) {
            ShRuleEvent brev;
            memset(&brev, 0, sizeof(brev));
            brev.round = lm->round;
            brev.alive_ops_end = seat_alive_ops[s];
            sh_match_rules_dispatch(lm->rules_rt, s, SH_RHOOK_BATTLE_RESULT, &brev);
        }
    }

    /* Pass 4: Handle 0-LP deaths with optional Revival deferral + AI rescues + 15s SETTLE window */
    if (hit_zero_mask != 0u) {
        bool can_revive_round = (!is_boss_round && lm_revival_enabled(lm));
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if ((hit_zero_mask & (UINT32_C(1) << (uint32_t)s)) == 0u) continue;
            ShMatchPlayer *p = &lm->match.players[s];
            ShLiveSeat *ls = &lm->seats[s];
            bool rescuable = false;
            if (can_revive_round && !ls->revived && !ls->left) {
                for (int32_t d = 0; d < lm->match.num_players; d++) {
                    if (d != s && (hit_zero_mask & (UINT32_C(1) << (uint32_t)d)) == 0u &&
                        lm_revival_donor_for(lm, d, s) && lm_revival_donor_eligible(lm, d)) {
                        rescuable = true;
                        break;
                    }
                }
            }
            if (rescuable) {
                p->hp = 0;
                p->eliminated = 1;
                ls->pending_death = true;
                ls->revival_unavail_reason[0] = '\0';
                mark_dirty_seat(lm, s, true);
            } else {
                p->hp = 0;
                p->eliminated = 1;
                ls->pending_death = false;
                if (ls->eliminated_round == 0) ls->eliminated_round = lm->round;
                const char *r = ls->revived ? "already-used"
                              : !can_revive_round ? "disabled"
                                                  : "donor-lp";
                copy_str_bounded(ls->revival_unavail_reason, sizeof(ls->revival_unavail_reason), r);
                lm_on_seat_eliminated(lm, s, now_ms);
                mark_dirty_seat(lm, s, true);
            }
        }

        /* AI teammates rescue pending humans immediately (highest LP first) */
        for (int32_t t = 0; t < lm->match.num_players; t++) {
            if (lm->match.players[t].is_bot || !lm_revival_target_eligible(lm, t)) continue;
            int32_t best_bot = -1;
            int32_t best_hp = -1;
            for (int32_t d = 0; d < lm->match.num_players; d++) {
                if (!lm->match.players[d].is_bot) continue;
                if (!lm_revival_donor_for(lm, d, t) || !lm_revival_donor_eligible(lm, d)) continue;
                if (lm->match.players[d].hp > best_hp) {
                    best_hp = lm->match.players[d].hp;
                    best_bot = d;
                }
            }
            if (best_bot >= 0) {
                lm_perform_rescue(lm, best_bot, t);
            }
        }

        /* If any pending deaths remain and at least one human donor has >= 11 LP, open 15s SETTLE window */
        bool has_human_donor = false;
        for (int32_t d = 0; d < lm->match.num_players; d++) {
            if (!lm->match.players[d].is_bot && lm_revival_donor_eligible(lm, d)) {
                has_human_donor = true;
                break;
            }
        }
        if (lm_any_pending_death(lm) && has_human_donor) {
            lm->revival_window_open = true;
            lm->revival_round = lm->round;
            lm->revival_deadline_ms = now_ms + SH_REVIVAL_WINDOW_MS;
            lm->phase_deadline_ms = lm->revival_deadline_ms;
            lm->dirty_public = true;
            lm->seq++;
            return;
        }
        lm_finalize_pending_deaths(lm, "donor-lp", now_ms);
    }

    if (lm->data_store && lm->cfg.team_lp <= 0) {
        if (!is_boss_round) {
            sync_team_lp_from_seats(lm);
        } else if (total_round_leaks > 0) {
            lm->team_lp -= total_round_leaks;
            if (lm->team_lp < 0) lm->team_lp = 0;
        }
    } else if (total_round_leaks > 0) {
        lm->team_lp -= total_round_leaks;
        if (lm->team_lp < 0) lm->team_lp = 0;
    }

    lm_finish_settle_transition(lm, now_ms);
}

/* =========================================================================
 * Main Match Ticker (sh_live_match_tick)
 * ========================================================================= */

void sh_live_match_tick(ShLiveMatch *lm, int64_t now_ms,
                        ShMatchEmitFn emit_fn, void *emit_ctx) {
    if (!lm) return;

    if (lm->paused || lm->offline_hold) {
        lm->last_tick_ms = now_ms;
        if (lm->offline_hold && lm->offline_hold_deadline_ms > 0 &&
            now_ms >= lm->offline_hold_deadline_ms &&
            lm->phase != SH_PHASE_RESULT && lm->phase != SH_PHASE_ENDED) {
            lm->offline_hold = false;
            lm->victory = false;
            copy_str_bounded(lm->end_reason, sizeof(lm->end_reason), "abandoned");
            enter_phase(lm, SH_PHASE_RESULT, now_ms);
        }
        if (lm->dirty_public) {
            emit_public_frame(lm, now_ms, emit_fn, emit_ctx);
            lm->dirty_public = false;
        }
        if (lm->dirty_private_mask != 0u) {
            uint32_t mask = lm->dirty_private_mask;
            lm->dirty_private_mask = 0u;
            for (int32_t s = 0; s < lm->match.num_players; s++) {
                if (mask & (UINT32_C(1) << (uint32_t)s)) {
                    emit_private_frame(lm, s, emit_fn, emit_ctx);
                }
            }
        }
        return;
    }

    bool deadline_hit = (!lm->timers_paused && lm->phase_deadline_ms > 0 && now_ms >= lm->phase_deadline_ms);

    /* Active vote timeouts (rerollVote in INFO_CHECK, kickVote in SP_DRAFT/PREP) */
    if (lm->reroll_vote_active && lm->reroll_vote_deadline_ms > 0 && now_ms >= lm->reroll_vote_deadline_ms) {
        lm_cancel_reroll_vote(lm, "timeout", -1, now_ms);
    }
    if (lm->kick_vote_active && lm->kick_vote_deadline_ms > 0 && now_ms >= lm->kick_vote_deadline_ms) {
        lm_fail_kick_vote(lm, "timeout");
    }

    switch (lm->phase) {
        case SH_PHASE_INFO_CHECK:
            sh_live_match_run_bots(lm, now_ms);
            if (!lm->reroll_vote_active && (all_alive_seats_ready(lm) || deadline_hit)) {
                enter_phase(lm, SH_PHASE_BAND_DRAFT, now_ms);
            }
            break;

        case SH_PHASE_BAND_DRAFT:
            sh_live_match_run_bots(lm, now_ms);
            if (deadline_hit) {
                /* First lock any held bands from free draft, then auto-pick remaining seats */
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    if (seat_alive(lm, s) && lm->seats[s].band_id < 0 && lm->seat_band_hold[s][0]) {
                        char hid[SH_LIVE_ID_MAX];
                        copy_str_bounded(hid, sizeof(hid), lm->seat_band_hold[s]);
                        lm->seat_band_hold[s][0] = '\0';
                        apply_seat_band(lm, s, 0, hid);
                        lm->match.players[s].ready = 1;
                    }
                }
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    if (seat_alive(lm, s) && lm->seats[s].band_id < 0) {
                        int32_t bpick = sh_rng_int(&lm->match.rng_misc, lm->cfg.num_bands > 0 ? lm->cfg.num_bands : 1);
                        const char *chosen_str = NULL;
                        if (lm->rules_catalog && lm->rules_catalog->band_count > 0) {
                            int32_t rnb = lm->rules_catalog->band_count;
                            int32_t start = sh_rng_int(&lm->match.rng_misc, rnb);
                            for (int32_t k = 0; k < rnb; k++) {
                                const char *cand = lm->rules_catalog->bands[(start + k) % rnb].band_id;
                                if (!live_band_taken(lm, cand, s)) {
                                    chosen_str = cand;
                                    bpick = (start + k) % rnb;
                                    break;
                                }
                            }
                        }
                        apply_seat_band(lm, s, bpick, chosen_str);
                        lm->match.players[s].ready = 1;
                    }
                }
            }
            if (all_alive_seats_picked_band(lm)) {
                finish_band_draft_transition(lm, now_ms);
            }
            break;

        case SH_PHASE_CUSTOM_CHECK:
            sh_live_match_run_bots(lm, now_ms);
            if (deadline_hit) {
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    if (seat_alive(lm, s) && !lm->seats[s].diy_bring_confirmed) {
                        lm->seats[s].diy_bring_confirmed = true;
                        copy_str_bounded(lm->seats[s].diy_bring_json, sizeof(lm->seats[s].diy_bring_json), "[]");
                        mark_dirty_seat(lm, s, true);
                    }
                }
            }
            if (all_alive_seats_confirmed_diy(lm)) {
                finish_custom_check_transition(lm, now_ms);
            }
            break;

        case SH_PHASE_SP_DRAFT:
            sh_live_match_run_bots(lm, now_ms);
            if (deadline_hit) {
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    if (seat_alive(lm, s) && lm->seats[s].sp_id < 0) {
                        live_sp_auto_pick_seat(lm, s);
                    }
                }
            }
            if (all_alive_seats_picked_sp(lm)) {
                enter_phase(lm, lm->data_store ? SH_PHASE_PREP : SH_PHASE_ROUND_START, now_ms);
            }
            break;

        case SH_PHASE_ROUND_START:
            execute_round_start(lm, now_ms);
            break;

        case SH_PHASE_PREP:
            sh_live_match_run_bots(lm, now_ms);
            if (all_alive_seats_ready(lm) || deadline_hit) {
                start_combat_phase(lm, now_ms);
            }
            break;

        case SH_PHASE_COMBAT:
        case SH_PHASE_FINAL_ASSAULT:
        case SH_PHASE_HIDDEN_CORE:
            if (lm->b_start_pending) {
                lm->b_start_pending = false;
                if (lm->dirty_public) {
                    emit_public_frame(lm, now_ms, emit_fn, emit_ctx);
                    lm->dirty_public = false;
                }
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    if (lm_battle_of_seat(lm, s)) {
                        emit_b_start_frame(lm, s, now_ms, emit_fn, emit_ctx);
                        emit_field_frame(lm, s, emit_fn, emit_ctx);
                    }
                }
            }
            step_combat_phase(lm, now_ms, emit_fn, emit_ctx);
            break;

        case SH_PHASE_UNITE:
            if (lm->b_start_pending) {
                lm->b_start_pending = false;
                if (lm->dirty_public) {
                    emit_public_frame(lm, now_ms, emit_fn, emit_ctx);
                    lm->dirty_public = false;
                }
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    emit_field_frame(lm, s, emit_fn, emit_ctx);
                }
            }
            step_unite_phase(lm, now_ms, emit_fn, emit_ctx);
            break;

        case SH_PHASE_SETTLE:
            if (lm->revival_window_open) {
                if (!lm_any_pending_death(lm) || now_ms >= lm->revival_deadline_ms) {
                    lm_finalize_pending_deaths(lm, "window-expired", now_ms);
                    lm_finish_settle_transition(lm, now_ms);
                }
            } else {
                execute_settle(lm, now_ms);
            }
            break;

        case SH_PHASE_RESULT:
            if (!lm->result_emitted) {
                emit_result_frame(lm, emit_fn, emit_ctx);
                lm->result_emitted = true;
            }
            if (now_ms >= lm->phase_deadline_ms) {
                enter_phase(lm, SH_PHASE_ENDED, now_ms);
            }
            break;

        case SH_PHASE_ENDED:
            break;
    }

    /* Emit dirty m.public & m.private frames */
    bool was_dirty_public = lm->dirty_public;
    uint32_t orig_priv_mask = lm->dirty_private_mask;
    if (lm->dirty_public) {
        emit_public_frame(lm, now_ms, emit_fn, emit_ctx);
        lm->dirty_public = false;
    }
    if (sh_phase_is_combat(lm->phase) && lm->b_start_pending) {
        lm->b_start_pending = false;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (lm_battle_of_seat(lm, s)) {
                if (lm->phase != SH_PHASE_UNITE) {
                    emit_b_start_frame(lm, s, now_ms, emit_fn, emit_ctx);
                }
                emit_field_frame(lm, s, emit_fn, emit_ctx);
            }
        }
    }
    if (lm->dirty_private_mask != 0u) {
        uint32_t mask = lm->dirty_private_mask;
        lm->dirty_private_mask = 0u;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (mask & (UINT32_C(1) << (uint32_t)s)) {
                emit_private_frame(lm, s, emit_fn, emit_ctx);
            }
        }
    }
    if (lm->phase == SH_PHASE_PREP && (was_dirty_public || orig_priv_mask != 0u) && emit_fn) {
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (!was_dirty_public && !(orig_priv_mask & (UINT32_C(1) << (uint32_t)s))) continue;
            if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) break;
            size_t flen = sh_live_match_emit_prep_field_json(lm, s, lm->emit_buf, lm->emit_buf_cap);
            if (flen >= lm->emit_buf_cap && ensure_emit_buf(lm, flen + 1u)) {
                flen = sh_live_match_emit_prep_field_json(lm, s, lm->emit_buf, lm->emit_buf_cap);
            }
            if (flen > 0u && flen < lm->emit_buf_cap) {
                emit_fn(emit_ctx, s, "m.field.prep", lm->emit_buf, flen);
            }
        }
    }
    if (lm->seat_peek_pending_mask != 0u) {
        uint32_t mask = lm->seat_peek_pending_mask;
        lm->seat_peek_pending_mask = 0u;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (mask & (UINT32_C(1) << (uint32_t)s)) {
                emit_peek_frame(lm, s, emit_fn, emit_ctx);
            }
        }
    }
    if (lm->seat_unit_stats_pending_mask != 0u) {
        uint32_t mask = lm->seat_unit_stats_pending_mask;
        lm->seat_unit_stats_pending_mask = 0u;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (mask & (UINT32_C(1) << (uint32_t)s)) {
                emit_unit_stats_frame(lm, s, emit_fn, emit_ctx);
            }
        }
    }
    if (lm->seat_follow_field_pending_mask != 0u && emit_fn) {
        uint32_t fmask = lm->seat_follow_field_pending_mask;
        lm->seat_follow_field_pending_mask = 0u;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (!(fmask & (UINT32_C(1) << (uint32_t)s))) continue;
            if (sh_phase_is_combat(lm->phase)) continue;
            int32_t tgt = lm->seats[s].watch_seat;
            if (!seat_valid(lm, tgt) || !seat_alive(lm, tgt) || tgt == s) continue;
            if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) break;
            size_t flen = sh_live_match_emit_prep_field_json(lm, tgt, lm->emit_buf, lm->emit_buf_cap);
            if (flen >= lm->emit_buf_cap && ensure_emit_buf(lm, flen + 1u)) {
                flen = sh_live_match_emit_prep_field_json(lm, tgt, lm->emit_buf, lm->emit_buf_cap);
            }
            if (flen > 0u && flen < lm->emit_buf_cap) {
                emit_fn(emit_ctx, s, "m.field", lm->emit_buf, flen);
            }
            size_t dlen = sh_live_match_emit_damage_snapshot(lm, lm->emit_buf, lm->emit_buf_cap);
            if (dlen > 0u && dlen < lm->emit_buf_cap) {
                emit_fn(emit_ctx, s, "m.damage", lm->emit_buf, dlen);
            }
        }
    }
    if (lm->pending_msg_count > 0) {
        int32_t cnt = lm->pending_msg_count;
        lm->pending_msg_count = 0;
        if (emit_fn) {
            for (int32_t mi = 0; mi < cnt; mi++) {
                const char *mj = lm->pending_msgs[mi].json;
                const char *mtype = "m.toast";
                if (strstr(mj, "\"t\":\"m.ticker\"")) mtype = "m.ticker";
                else if (strstr(mj, "\"t\":\"m.layer\"")) mtype = "m.layer";
                else if (strstr(mj, "\"t\":\"m.removed\"")) mtype = "m.removed";
                emit_fn(emit_ctx, lm->pending_msgs[mi].target_seat, mtype, mj, strlen(mj));
            }
        }
    }
    if (lm->pending_notice_json[0] != '\0') {
        if (emit_fn) {
            emit_fn(emit_ctx, SH_EMIT_ALL, "m.notice", lm->pending_notice_json, strlen(lm->pending_notice_json));
        }
        lm->pending_notice_json[0] = '\0';
    }
    if (lm->pending_emote_seat >= 0 && lm->pending_emote_id[0] != '\0') {
        int32_t es = lm->pending_emote_seat;
        char eid[32];
        copy_str_bounded(eid, sizeof(eid), lm->pending_emote_id);
        lm->pending_emote_seat = -1;
        lm->pending_emote_id[0] = '\0';
        if (emit_fn && seat_valid(lm, es) && ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) {
            ShJsonBuf jb;
            jbuf_init(&jb, lm->emit_buf, lm->emit_buf_cap);
            JBUF_LIT(&jb, "{\"t\":\"m.emote\",\"playerId\":");
            jbuf_str(&jb, lm->player_ids[es]);
            JBUF_LIT(&jb, ",\"id\":");
            jbuf_str(&jb, eid);
            jbuf_char(&jb, '}');
            size_t elen = jbuf_finish(&jb);
            if (elen > 0u && elen < lm->emit_buf_cap) {
                emit_fn(emit_ctx, SH_EMIT_ALL, "m.emote", lm->emit_buf, elen);
            }
        }
    }
    if (lm->pending_bond_plan_seat >= 0 && lm->pending_bond_plan_seat < lm->match.num_players) {
        int32_t bs = lm->pending_bond_plan_seat;
        lm->pending_bond_plan_seat = -1;
        if (emit_fn && ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) {
            ShJsonBuf jb;
            jbuf_init(&jb, lm->emit_buf, lm->emit_buf_cap);
            JBUF_LIT(&jb, "{\"t\":\"m.notice\",\"kind\":\"bondPlan\",\"playerId\":");
            jbuf_str(&jb, lm->player_ids[bs]);
            JBUF_LIT(&jb, ",\"name\":");
            jbuf_str(&jb, lm->player_names[bs]);
            JBUF_LIT(&jb, ",\"bondId\":");
            if (lm->seat_bond_plan[bs][0]) jbuf_str(&jb, lm->seat_bond_plan[bs]);
            else JBUF_LIT(&jb, "null");
            JBUF_LIT(&jb, ",\"subIds\":[");
            for (int32_t k = 0; k < lm->seat_bond_plan_sub_cnt[bs] && k < 4; k++) {
                if (k > 0) jbuf_char(&jb, ',');
                jbuf_str(&jb, lm->seat_bond_plan_sub[bs][k]);
            }
            JBUF_LIT(&jb, "]}");
            size_t nlen = jbuf_finish(&jb);
            if (nlen > 0u && nlen < lm->emit_buf_cap) {
                emit_fn(emit_ctx, SH_EMIT_ALL, "m.notice", lm->emit_buf, nlen);
            }
        }
    }
    if (lm->phase == SH_PHASE_RESULT && !lm->result_emitted) {
        emit_result_frame(lm, emit_fn, emit_ctx);
        lm->result_emitted = true;
    }
}

/* =========================================================================
 * Full Live-Match CRC-32 Checkpoint Save & Load
 * ========================================================================= */

typedef struct ShLiveCheckpointHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t payload_bytes;
    uint32_t crc32;
    uint32_t match_blob_bytes;
    uint32_t num_players;
} ShLiveCheckpointHeader; /* 24 bytes */

typedef struct ShLiveCheckpointMeta {
    uint32_t phase;
    int32_t  round;
    int32_t  max_rounds;
    int32_t  boss_round;
    int32_t  hidden_round;
    int32_t  setup_revision;
    int64_t  match_started_ms;
    int64_t  phase_started_ms;
    int64_t  phase_deadline_ms;
    int64_t  last_tick_ms;
    double   combat_accum_ms;
    int32_t  combat_speed;
    int32_t  team_lp;
    int32_t  team_max_lp;
    int32_t  rounds_passed;
    double   shared_boss_hp;
    double   shared_boss_max_hp;
    uint64_t seq;
    uint32_t match_seed;
    uint32_t battle_seq;
    uint8_t  victory;
    uint8_t  result_emitted;
    uint8_t  paused;
    uint8_t  b_start_pending;
    uint8_t  hidden_core_unlocked;
    uint8_t  hidden_core_active;
    uint8_t  hidden_core_cleared;
    uint8_t  has_rules_blob;
} ShLiveCheckpointMeta;

#define SH_RULES_POD_OFFSET offsetof(ShMatchRulesRuntime, rng_draft)
#define SH_RULES_POD_BYTES  (sizeof(ShMatchRulesRuntime) - SH_RULES_POD_OFFSET)

typedef struct ShLiveSeatPacked {
    int32_t  band_id;
    int32_t  sp_id;
    int32_t  choice_id;
    int32_t  watch_seat;
    int32_t  total_kills;
    int32_t  total_leaks;
    int32_t  rounds_won;
    int32_t  rounds_lost;
    int32_t  bot_refine_moves;
    int32_t  gold_spent;
    int32_t  refreshes;
    int32_t  merges;
    int32_t  items_equipped;
    int32_t  lp_lost;
    int32_t  perfect_rounds;
    int32_t  eliminated_round;
    uint32_t last_ack;
    uint8_t  left;
    uint8_t  connected;
    uint8_t  autoplay;
    uint8_t  revived;
    uint8_t  pending_death;
    uint8_t  speed_vote;
    uint8_t  _pad[2];
    double   total_boss_dmg;
    double   total_dmg_dealt;
    char     band_id_str[SH_LIVE_ID_MAX];
} ShLiveSeatPacked;

size_t sh_live_match_checkpoint_size(const ShLiveMatch *lm) {
    if (!lm) return 0u;
    size_t match_sz = sh_match_checkpoint_size(&lm->match);
    size_t np = (lm->match.num_players >= 0 && lm->match.num_players <= SH_MAX_PLAYER_CAPACITY)
                    ? (size_t)lm->match.num_players : 0u;
    size_t rules_sz = lm->rules_rt ? SH_RULES_POD_BYTES : 0u;
    return sizeof(ShLiveCheckpointHeader)
         + sizeof(ShLiveCheckpointMeta)
         + np * sizeof(ShLiveSeatPacked)
         + match_sz
         + rules_sz;
}

ShLiveErr sh_live_match_checkpoint_save(const ShLiveMatch *lm,
                                        uint8_t *buf, size_t buf_cap,
                                        size_t *out_len) {
    if (!lm || !buf) return SH_LIVE_ERR_INVALID_ARG;
    size_t total = sh_live_match_checkpoint_size(lm);
    if (out_len) *out_len = total;
    if (buf_cap < total) return SH_LIVE_ERR_BUF_TOO_SMALL;

    size_t np = (size_t)lm->match.num_players;
    uint8_t *payload = buf + sizeof(ShLiveCheckpointHeader);
    uint8_t *p = payload;

    ShLiveCheckpointMeta meta;
    memset(&meta, 0, sizeof(meta));
    meta.phase = (uint32_t)lm->phase;
    meta.round = lm->round;
    meta.max_rounds = lm->max_rounds;
    meta.boss_round = lm->boss_round;
    meta.hidden_round = lm->hidden_round;
    meta.setup_revision = lm->setup_revision;
    meta.match_started_ms = lm->match_started_ms;
    meta.phase_started_ms = lm->phase_started_ms;
    meta.phase_deadline_ms = lm->phase_deadline_ms;
    meta.last_tick_ms = lm->last_tick_ms;
    meta.combat_accum_ms = lm->combat_accum_ms;
    meta.combat_speed = lm->combat_speed;
    meta.team_lp = lm->team_lp;
    meta.team_max_lp = lm->team_max_lp;
    meta.rounds_passed = lm->rounds_passed;
    meta.shared_boss_hp = lm->shared_boss_hp;
    meta.shared_boss_max_hp = lm->shared_boss_max_hp;
    meta.seq = lm->seq;
    meta.match_seed = lm->match_seed;
    meta.battle_seq = lm->battle_seq;
    meta.victory = lm->victory ? 1u : 0u;
    meta.result_emitted = lm->result_emitted ? 1u : 0u;
    meta.paused = lm->paused ? 1u : 0u;
    meta.b_start_pending = lm->b_start_pending ? 1u : 0u;
    meta.hidden_core_unlocked = lm->hidden_core_unlocked ? 1u : 0u;
    meta.hidden_core_active = lm->hidden_core_active ? 1u : 0u;
    meta.hidden_core_cleared = lm->hidden_core_cleared ? 1u : 0u;
    meta.has_rules_blob = lm->rules_rt ? 1u : 0u;

    memcpy(p, &meta, sizeof(meta));
    p += sizeof(meta);

    for (size_t s = 0; s < np; s++) {
        ShLiveSeatPacked sp;
        memset(&sp, 0, sizeof(sp));
        sp.band_id = lm->seats[s].band_id;
        sp.sp_id = lm->seats[s].sp_id;
        sp.choice_id = lm->seats[s].choice_id;
        sp.watch_seat = lm->seats[s].watch_seat;
        sp.total_kills = lm->seats[s].total_kills;
        sp.total_leaks = lm->seats[s].total_leaks;
        sp.rounds_won = lm->seats[s].rounds_won;
        sp.rounds_lost = lm->seats[s].rounds_lost;
        sp.bot_refine_moves = lm->seats[s].bot_refine_moves;
        sp.gold_spent = lm->seats[s].gold_spent;
        sp.refreshes = lm->seats[s].refreshes;
        sp.merges = lm->seats[s].merges;
        sp.items_equipped = lm->seats[s].items_equipped;
        sp.lp_lost = lm->seats[s].lp_lost;
        sp.perfect_rounds = lm->seats[s].perfect_rounds;
        sp.eliminated_round = lm->seats[s].eliminated_round;
        sp.last_ack = lm->last_ack[s];
        sp.left = lm->seats[s].left ? 1u : 0u;
        sp.connected = lm->seats[s].connected ? 1u : 0u;
        sp.autoplay = lm->seats[s].autoplay ? 1u : 0u;
        sp.revived = lm->seats[s].revived ? 1u : 0u;
        sp.pending_death = lm->seats[s].pending_death ? 1u : 0u;
        sp.speed_vote = lm->seats[s].speed_vote ? 1u : 0u;
        sp.total_boss_dmg = lm->seats[s].total_boss_dmg;
        sp.total_dmg_dealt = lm->seats[s].total_dmg_dealt;
        copy_str_bounded(sp.band_id_str, sizeof(sp.band_id_str), lm->seats[s].band_id_str);
        memcpy(p, &sp, sizeof(sp));
        p += sizeof(sp);
    }

    size_t match_blob_cap = (size_t)((buf + buf_cap) - p);
    size_t match_blob_len = 0u;
    ShMatchErr merr = sh_match_checkpoint_save(&lm->match, p, match_blob_cap, &match_blob_len);
    if (merr != SH_MATCH_OK) return map_match_err(merr);
    p += match_blob_len;

    if (lm->rules_rt) {
        memcpy(p, (const uint8_t *)lm->rules_rt + SH_RULES_POD_OFFSET, SH_RULES_POD_BYTES);
        p += SH_RULES_POD_BYTES;
    }

    size_t payload_bytes = (size_t)(p - payload);
    ShLiveCheckpointHeader hdr;
    hdr.magic = SH_LIVE_CHECKPOINT_MAGIC;
    hdr.version = SH_LIVE_CHECKPOINT_VERSION;
    hdr.payload_bytes = (uint32_t)payload_bytes;
    hdr.crc32 = sh_match_crc32(payload, payload_bytes);
    hdr.match_blob_bytes = (uint32_t)match_blob_len;
    hdr.num_players = (uint32_t)np;
    memcpy(buf, &hdr, sizeof(hdr));

    if (out_len) *out_len = sizeof(ShLiveCheckpointHeader) + payload_bytes;
    return SH_LIVE_OK;
}

ShLiveErr sh_live_match_checkpoint_load(ShLiveMatch *lm,
                                        const ShLiveMatchConfig *resources_cfg,
                                        const uint8_t *buf, size_t buf_len) {
    if (!lm || !resources_cfg || !resources_cfg->catalog || !buf) {
        return SH_LIVE_ERR_INVALID_ARG;
    }
    if (buf_len < sizeof(ShLiveCheckpointHeader)) return SH_LIVE_ERR_CORRUPT;

    ShLiveCheckpointHeader hdr;
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != SH_LIVE_CHECKPOINT_MAGIC || hdr.version != SH_LIVE_CHECKPOINT_VERSION) {
        return SH_LIVE_ERR_CORRUPT;
    }
    if (hdr.num_players < 1u || hdr.num_players > SH_MAX_PLAYER_CAPACITY) {
        return SH_LIVE_ERR_CORRUPT;
    }
    size_t min_payload = sizeof(ShLiveCheckpointMeta)
                       + (size_t)hdr.num_players * sizeof(ShLiveSeatPacked)
                       + (size_t)hdr.match_blob_bytes;
    if ((size_t)hdr.payload_bytes < min_payload ||
        ((size_t)hdr.payload_bytes != min_payload &&
         (size_t)hdr.payload_bytes != min_payload + SH_RULES_POD_BYTES) ||
        buf_len < sizeof(ShLiveCheckpointHeader) + (size_t)hdr.payload_bytes) {
        return SH_LIVE_ERR_CORRUPT;
    }

    const uint8_t *payload = buf + sizeof(ShLiveCheckpointHeader);
    uint32_t actual_crc = sh_match_crc32(payload, (size_t)hdr.payload_bytes);
    if (actual_crc != hdr.crc32) return SH_LIVE_ERR_CORRUPT;

    /* Initialize shell cleanly using resources_cfg */
    ShLiveMatchConfig init_cfg = *resources_cfg;
    init_cfg.num_players = (int32_t)hdr.num_players;
    ShLiveErr ierr = sh_live_match_init(lm, &init_cfg);
    if (ierr != SH_LIVE_OK) return ierr;

    const uint8_t *p = payload;
    ShLiveCheckpointMeta meta;
    memcpy(&meta, p, sizeof(meta));
    p += sizeof(meta);

    if (meta.phase > (uint32_t)SH_PHASE_ENDED) {
        sh_live_match_deinit(lm);
        return SH_LIVE_ERR_CORRUPT;
    }

    lm->phase = (ShMatchPhase)meta.phase;
    lm->round = meta.round;
    lm->max_rounds = meta.max_rounds;
    lm->boss_round = meta.boss_round;
    lm->hidden_round = meta.hidden_round;
    lm->setup_revision = meta.setup_revision;
    lm->match_started_ms = meta.match_started_ms;
    lm->phase_started_ms = meta.phase_started_ms;
    lm->phase_deadline_ms = meta.phase_deadline_ms;
    lm->last_tick_ms = meta.last_tick_ms;
    lm->combat_accum_ms = meta.combat_accum_ms;
    lm->combat_speed = meta.combat_speed;
    lm->team_lp = meta.team_lp;
    lm->team_max_lp = meta.team_max_lp;
    lm->rounds_passed = meta.rounds_passed;
    lm->shared_boss_hp = meta.shared_boss_hp;
    lm->shared_boss_max_hp = meta.shared_boss_max_hp;
    lm->seq = meta.seq;
    lm->match_seed = meta.match_seed;
    lm->battle_seq = meta.battle_seq;
    lm->victory = meta.victory != 0u;
    lm->result_emitted = meta.result_emitted != 0u;
    lm->paused = meta.paused != 0u;
    lm->b_start_pending = meta.b_start_pending != 0u;
    lm->hidden_core_unlocked = meta.hidden_core_unlocked != 0u;
    lm->hidden_core_active = meta.hidden_core_active != 0u;
    lm->hidden_core_cleared = meta.hidden_core_cleared != 0u;

    for (uint32_t s = 0; s < hdr.num_players; s++) {
        ShLiveSeatPacked sp;
        memcpy(&sp, p, sizeof(sp));
        p += sizeof(sp);
        lm->seats[s].band_id = sp.band_id;
        lm->seats[s].sp_id = sp.sp_id;
        lm->seats[s].choice_id = sp.choice_id;
        lm->seats[s].watch_seat = sp.watch_seat;
        lm->seats[s].total_kills = sp.total_kills;
        lm->seats[s].total_leaks = sp.total_leaks;
        lm->seats[s].rounds_won = sp.rounds_won;
        lm->seats[s].rounds_lost = sp.rounds_lost;
        lm->seats[s].bot_refine_moves = sp.bot_refine_moves;
        lm->seats[s].gold_spent = sp.gold_spent;
        lm->seats[s].refreshes = sp.refreshes;
        lm->seats[s].merges = sp.merges;
        lm->seats[s].items_equipped = sp.items_equipped;
        lm->seats[s].lp_lost = sp.lp_lost;
        lm->seats[s].perfect_rounds = sp.perfect_rounds;
        lm->seats[s].eliminated_round = sp.eliminated_round;
        lm->last_ack[s] = sp.last_ack;
        lm->seats[s].left = sp.left != 0u;
        lm->seats[s].connected = sp.connected != 0u;
        lm->seats[s].autoplay = sp.autoplay != 0u;
        lm->seats[s].revived = sp.revived != 0u;
        lm->seats[s].pending_death = sp.pending_death != 0u;
        lm->seats[s].speed_vote = sp.speed_vote != 0u;
        lm->seats[s].total_boss_dmg = sp.total_boss_dmg;
        lm->seats[s].total_dmg_dealt = sp.total_dmg_dealt;
        copy_str_bounded(lm->seats[s].band_id_str, sizeof(lm->seats[s].band_id_str), sp.band_id_str);
    }

    ShMatchErr merr = sh_match_checkpoint_load(&lm->match, resources_cfg->catalog,
                                               p, (size_t)hdr.match_blob_bytes);
    if (merr != SH_MATCH_OK) {
        sh_live_match_deinit(lm);
        return map_match_err(merr);
    }
    p += hdr.match_blob_bytes;

    if (meta.has_rules_blob && lm->rules_rt &&
        (size_t)hdr.payload_bytes == min_payload + SH_RULES_POD_BYTES) {
        memcpy((uint8_t *)lm->rules_rt + SH_RULES_POD_OFFSET, p, SH_RULES_POD_BYTES);
    }

    sh_wire_tracker_init(&lm->wire,
                         (double)lm->combat_speed * (lm->data_store ? 2.0 : 1.0),
                         lm->cfg.snap_hz, lm->last_tick_ms);
    lm->dirty_public = true;
    mark_dirty_all_priv(lm);
    return SH_LIVE_OK;
}

static void lm_test_audit_record(ShLiveMatch *lm, int32_t seat, const char *cmd,
                                 const char *args_json, int64_t now_ms,
                                 bool ok, const char *code) {
    if (!lm || !seat_valid(lm, seat)) return;
    ShTestLogEntry e;
    memset(&e, 0, sizeof(e));
    e.seq = ++lm->test_seq;
    copy_str_bounded(e.player_id, sizeof(e.player_id), lm->player_ids[seat]);
    copy_str_bounded(e.cmd, sizeof(e.cmd), (cmd && cmd[0]) ? cmd : "invalid");
    if (args_json && args_json[0] == '{') {
        copy_str_bounded(e.args_json, sizeof(e.args_json), args_json);
    } else {
        copy_str_bounded(e.args_json, sizeof(e.args_json), "{}");
    }
    int64_t rel_ms = (now_ms >= lm->match_started_ms) ? (now_ms - lm->match_started_ms) : 0;
    e.at_ms = rel_ms;
    e.ok = ok;
    if (code && code[0]) copy_str_bounded(e.code, sizeof(e.code), code);
    if (lm->test_log_count < SH_TEST_PUBLIC_LOG_CAP) {
        lm->test_log[lm->test_log_count++] = e;
    } else {
        memmove(&lm->test_log[0], &lm->test_log[1],
                (SH_TEST_PUBLIC_LOG_CAP - 1u) * sizeof(ShTestLogEntry));
        lm->test_log[SH_TEST_PUBLIC_LOG_CAP - 1u] = e;
    }
    if (ok) lm->test_actions++;
    lm->dirty_public = true;
}

static bool lm_test_is_sole_human(const ShLiveMatch *lm, int32_t seat) {
    if (!lm || !seat_valid(lm, seat) || lm->match.players[seat].is_bot) return false;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (s != seat && !lm->match.players[s].is_bot) return false;
    }
    return true;
}

static bool lm_test_is_shared_cmd(const char *cmd) {
    return strcmp(cmd, "round") == 0 || strcmp(cmd, "phase") == 0 ||
           strcmp(cmd, "timers") == 0 || strcmp(cmd, "hp") == 0 ||
           strcmp(cmd, "teamLp") == 0;
}

SH_API ShLiveErr sh_live_match_apply_test_cmd_ex(ShLiveMatch *lm, int32_t seat,
                                                 const char *cmd, const char *arg_str,
                                                 int64_t arg_int, bool has_int,
                                                 bool arg_bool, bool has_bool,
                                                 const char *args_json,
                                                 int64_t now_ms) {
    if (!lm || !seat_valid(lm, seat) || !cmd || !cmd[0]) return SH_LIVE_ERR_BAD_CMD;
    if (!lm->is_test) return SH_LIVE_ERR_BAD_CMD;
    if ((lm->cfg.exp_flags & SH_EXP_CONSOLE) != 0u &&
        lm_test_is_shared_cmd(cmd) && !lm_test_is_sole_human(lm, seat)) {
        lm_test_audit_record(lm, seat, cmd, "{\"rejected\":true}", now_ms, false, "TEST_FORBIDDEN");
        return SH_LIVE_ERR_WRONG_PHASE;
    }
    ShMatchPlayer *p = &lm->match.players[seat];
    ShLiveSeat *ls = &lm->seats[seat];
    ShLiveErr res = SH_LIVE_ERR_BAD_CMD;
    const char *err_code = "BAD_MSG";

    if (strcmp(cmd, "timers") == 0) {
        if (has_bool) {
            lm->timers_paused = !arg_bool;
            if (!arg_bool) {
                lm->phase_deadline_ms = 0;
            } else if (lm->phase_deadline_ms == 0) {
                lm->phase_deadline_ms = now_ms + 30000;
            }
            lm->dirty_public = true;
            res = SH_LIVE_OK;
        }
    } else if (strcmp(cmd, "funds") == 0) {
        if (has_int && arg_int >= 0 && arg_int <= 99999) {
            p->gold = (int32_t)arg_int;
            mark_dirty_seat(lm, seat, true);
            res = SH_LIVE_OK;
        }
    } else if (strcmp(cmd, "lp") == 0) {
        if (has_int && arg_int >= 0 && arg_int <= 999) {
            p->hp = (int32_t)arg_int;
            mark_dirty_seat(lm, seat, true);
            res = SH_LIVE_OK;
        }
    } else if (strcmp(cmd, "hp") == 0 || strcmp(cmd, "teamLp") == 0) {
        if (has_int && arg_int >= 0 && arg_int <= 9999) {
            lm->team_lp = (int32_t)arg_int;
            if (lm->team_lp > lm->team_max_lp) lm->team_max_lp = lm->team_lp;
            lm->dirty_public = true;
            res = SH_LIVE_OK;
        }
    } else if (strcmp(cmd, "round") == 0) {
        if (has_int && arg_int >= 1 && arg_int <= lm->max_rounds + 2) {
            lm->round = (int32_t)arg_int;
            lm->match.round = (int32_t)arg_int;
            if (lm->data_store && ((lm->boss_round > 0 && lm->round == lm->boss_round) || lm->hidden_core_active)) {
                lm_build_boss_pairs(lm);
            }
            lm->dirty_public = true;
            mark_dirty_all_priv(lm);
            res = SH_LIVE_OK;
        }
    } else if (strcmp(cmd, "phase") == 0) {
        if (arg_str && arg_str[0]) {
            ShMatchPhase np = lm->phase;
            bool ok_p = true;
            if (strcmp(arg_str, "INFO_CHECK") == 0)       np = SH_PHASE_INFO_CHECK;
            else if (strcmp(arg_str, "BAND_DRAFT") == 0)  np = SH_PHASE_BAND_DRAFT;
            else if (strcmp(arg_str, "CUSTOM_CHECK") == 0 || strcmp(arg_str, "battleCheck") == 0)
                                                          np = SH_PHASE_CUSTOM_CHECK;
            else if (strcmp(arg_str, "SP_DRAFT") == 0 || strcmp(arg_str, "sp") == 0)
                                                          np = SH_PHASE_SP_DRAFT;
            else if (strcmp(arg_str, "PREP") == 0 || strcmp(arg_str, "prep") == 0)
                                                          np = SH_PHASE_PREP;
            else if (strcmp(arg_str, "COMBAT") == 0 || strcmp(arg_str, "combat") == 0) {
                start_combat_phase(lm, now_ms);
                res = SH_LIVE_OK;
                ok_p = false;
            } else if (strcmp(arg_str, "advance") == 0) {
                if (lm->phase == SH_PHASE_INFO_CHECK)       np = SH_PHASE_BAND_DRAFT;
                else if (lm->phase == SH_PHASE_BAND_DRAFT)  { finish_band_draft_transition(lm, now_ms); res = SH_LIVE_OK; ok_p = false; }
                else if (lm->phase == SH_PHASE_CUSTOM_CHECK){ finish_custom_check_transition(lm, now_ms); res = SH_LIVE_OK; ok_p = false; }
                else if (lm->phase == SH_PHASE_SP_DRAFT)    np = SH_PHASE_PREP;
                else if (lm->phase == SH_PHASE_PREP)        { start_combat_phase(lm, now_ms); res = SH_LIVE_OK; ok_p = false; }
                else if (sh_phase_is_combat(lm->phase))     {
                    for (int32_t s = 0; s < lm->match.num_players; s++) {
                        if (lm->battles[s] && !lm->battles[s]->finished) {
                            lm->battles[s]->finished = true;
                            lm->battles[s]->reason = SH_END_CLEARED;
                        }
                    }
                    if (lm->unite_battle && !lm->unite_battle->finished) {
                        lm->unite_battle->finished = true;
                        lm->unite_battle->reason = SH_END_CLEARED;
                    }
                    np = SH_PHASE_SETTLE;
                } else if (lm->phase == SH_PHASE_SETTLE)    { lm_finish_settle_transition(lm, now_ms); res = SH_LIVE_OK; ok_p = false; }
                else ok_p = false;
            } else if (strcmp(arg_str, "RESULT") == 0)      { lm->victory = true; enter_phase(lm, SH_PHASE_RESULT, now_ms); res = SH_LIVE_OK; ok_p = false; }
            else ok_p = false;
            if (ok_p) {
                enter_phase(lm, np, now_ms);
                res = SH_LIVE_OK;
            }
        }
    } else if (strcmp(cmd, "level") == 0) {
        if (p->level < 6) {
            p->level++;
            p->xp = 0;
            if (lm->rules_rt) sh_band_sync_command(lm->rules_rt, seat);
            mark_dirty_seat(lm, seat, true);
        }
        res = SH_LIVE_OK;
    } else if (strcmp(cmd, "strategy") == 0) {
        if (arg_str && arg_str[0]) {
            int32_t bi = lm->rules_catalog ? sh_rules_find_band(lm->rules_catalog, arg_str) : -1;
            apply_seat_band(lm, seat, bi >= 0 ? bi : 0, arg_str);
            if (lm->rules_rt) {
                sh_band_sync_command(lm->rules_rt, seat);
                if (lm->phase == SH_PHASE_PREP) sh_band_begin_command_prep(lm->rules_rt, seat);
            }
            mark_dirty_seat(lm, seat, true);
            if (lm->phase == SH_PHASE_BAND_DRAFT) {
                p->ready = 1;
                if (all_alive_humans_picked_band(lm)) {
                    sh_live_match_run_bots(lm, now_ms);
                    if (all_alive_seats_picked_band(lm)) {
                        finish_band_draft_transition(lm, now_ms);
                    }
                }
            }
            res = SH_LIVE_OK;
        }
    } else if (strcmp(cmd, "bond") == 0) {
        if (arg_str && arg_str[0] && lm->rules_rt && lm->rules_catalog) {
            int32_t rbi = sh_rules_find_bond(lm->rules_catalog, arg_str);
            if (rbi >= 0 && rbi < SH_RULES_MAX_BONDS) {
                int32_t max_lay = (lm->cfg.exp_flags & SH_EXP_DISABLE_LAYER_CAP) ? 99999 : 999;
                int32_t parsed_layers = -1, parsed_count = -1;
                bool has_lay = false, has_cnt = false;
                if (args_json && args_json[0] == '{') {
                    const char *lv = lm_json_find_in_obj(args_json, "layers");
                    if (lv && lm_json_read_int_val(lv, &parsed_layers)) has_lay = true;
                    const char *cv = lm_json_find_in_obj(args_json, "count");
                    if (cv && lm_json_read_int_val(cv, &parsed_count)) has_cnt = true;
                }
                if (!has_lay && !has_cnt && has_int) {
                    parsed_layers = (int32_t)arg_int;
                    has_lay = true;
                }
                res = SH_LIVE_OK;
                if (has_lay) {
                    int32_t cur = lm->rules_rt->seats[seat].layers[rbi];
                    if (parsed_layers < cur || parsed_layers > max_lay) {
                        res = SH_LIVE_ERR_BAD_TARGET;
                        err_code = "BAD_TARGET";
                    } else {
                        int32_t add = parsed_layers - cur;
                        lm->rules_rt->seats[seat].layers[rbi] = parsed_layers;
                        if (add > 0) lm_push_layer(lm, seat, arg_str, add);
                    }
                }
                if (res == SH_LIVE_OK && has_cnt) {
                    if (parsed_count < 0 || parsed_count > 30) {
                        res = SH_LIVE_ERR_BAD_TARGET;
                        err_code = "BAD_TARGET";
                    } else {
                        lm->rules_rt->seats[seat].bond_count_bonus[rbi] = parsed_count;
                    }
                }
                if (res == SH_LIVE_OK) {
                    sync_seat_bonds(lm, seat);
                    mark_dirty_seat(lm, seat, true);
                }
            } else {
                res = SH_LIVE_ERR_BAD_TARGET;
                err_code = "BAD_TARGET";
            }
        }
    } else if (strcmp(cmd, "token") == 0) {
        if (arg_str && arg_str[0] && lm->data_store) {
            int32_t mci = -1;
            if (lm->match.catalog) {
                for (int32_t ci = 0; ci < lm->match.catalog->num_chess; ci++) {
                    char ctmp[32];
                    if (strcmp(resolve_chess_id_str(lm, ci, ctmp), arg_str) == 0) { mci = ci; break; }
                }
            }
            if (mci < 0 && lm->data_store->token_count > 0) {
                for (int32_t ti = 0; ti < lm->data_store->token_count; ti++) {
                    if (strcmp(lm->data_store->tokens[ti].token_id, arg_str) == 0) {
                        mci = 0;
                        break;
                    }
                }
            }
            if (mci >= 0) {
                ShMatchUnit u;
                memset(&u, 0, sizeof(u));
                u.uid = ++lm->match.next_uid;
                u.chess_idx = (int16_t)mci;
                u.r = -1; u.c = -1;
                u.star = 1u;
                u.kind = SH_PIECE_CHESS;
                u.active = 1u;
                for (int32_t ei = 0; ei < SH_MATCH_MAX_EQUIP; ei++) u.items[ei] = -1;
                for (int32_t hi = 0; hi < SH_MATCH_HAND_SLOTS && res != SH_LIVE_OK; hi++) {
                    if (!p->hand[hi].active) {
                        p->hand[hi] = u;
                        sync_seat_bonds(lm, seat);
                        mark_dirty_seat(lm, seat, true);
                        res = SH_LIVE_OK;
                    }
                }
                if (res != SH_LIVE_OK) { res = SH_LIVE_ERR_HAND_FULL; err_code = "HAND_FULL"; }
            } else {
                res = SH_LIVE_ERR_BAD_SLOT;
                err_code = "BAD_TARGET";
            }
        }
    } else if (strcmp(cmd, "bounty") == 0) {
        int64_t cnt = has_int ? arg_int : 1;
        if (arg_str && arg_str[0] && cnt >= 1 && cnt <= 20 && lm->data_store) {
            int32_t eidx = sh_data_find_enemy(lm->data_store, arg_str);
            bool is_leader = false;
            for (int32_t bi = 0; bi < lm->data_store->boss_count; bi++) {
                if (strcmp(lm->data_store->bosses[bi].enemy_key, arg_str) == 0) {
                    is_leader = true;
                    break;
                }
            }
            if (eidx < 0 || is_leader || (int32_t)lm->seat_test_bounty_cnt[seat] + (int32_t)cnt > 20) {
                res = SH_LIVE_ERR_BAD_TARGET;
                err_code = "BAD_TARGET";
            } else {
                for (int64_t k = 0; k < cnt && lm->seat_test_bounty_cnt[seat] < 20u; k++) {
                    copy_str_bounded(lm->seat_test_bounty_key[seat][lm->seat_test_bounty_cnt[seat]++],
                                     48u, arg_str);
                }
                mark_dirty_seat(lm, seat, true);
                res = SH_LIVE_OK;
            }
        } else {
            res = SH_LIVE_ERR_BAD_TARGET;
            err_code = "BAD_TARGET";
        }
    } else if (strcmp(cmd, "chess") == 0) {
        if (arg_str && arg_str[0] && lm->data_store) {
            int32_t did = -1;
            for (int32_t ci = 0; ci < lm->data_store->chess_count; ci++) {
                if (strcmp(lm->data_store->chess[ci].chess_id, arg_str) == 0) { did = ci; break; }
            }
            if (did >= 0) {
                /* Map to match catalog chess_idx when present so m.private.hand emits exact id */
                int32_t mci = -1;
                if (lm->match.catalog) {
                    for (int32_t ci = 0; ci < lm->match.catalog->num_chess; ci++) {
                        char ctmp[32];
                        if (strcmp(resolve_chess_id_str(lm, ci, ctmp), arg_str) == 0) { mci = ci; break; }
                    }
                }
                if (mci >= 0) {
                    ShMatchUnit u;
                    memset(&u, 0, sizeof(u));
                    u.uid = ++lm->match.next_uid;
                    u.chess_idx = (int16_t)mci;
                    u.r = -1; u.c = -1;
                    u.star = 1u;
                    u.kind = SH_PIECE_CHESS;
                    u.active = 1u;
                    for (int32_t ei = 0; ei < SH_MATCH_MAX_EQUIP; ei++) u.items[ei] = -1;
                    for (int32_t hi = 0; hi < SH_MATCH_HAND_SLOTS && res != SH_LIVE_OK; hi++) {
                        if (!p->hand[hi].active) {
                            p->hand[hi] = u;
                            sync_seat_bonds(lm, seat);
                            mark_dirty_seat(lm, seat, true);
                            res = SH_LIVE_OK;
                        }
                    }
                    for (int32_t bi = 0; bi < SH_MATCH_BENCH_SLOTS && res != SH_LIVE_OK; bi++) {
                        if (!p->bench[bi].active) {
                            p->bench[bi] = u;
                            sync_seat_bonds(lm, seat);
                            mark_dirty_seat(lm, seat, true);
                            res = SH_LIVE_OK;
                        }
                    }
                    if (res != SH_LIVE_OK) { res = SH_LIVE_ERR_HAND_FULL; err_code = "HAND_FULL"; }
                } else {
                    res = SH_LIVE_ERR_BAD_SLOT;
                    err_code = "BAD_TARGET";
                }
            } else {
                res = SH_LIVE_ERR_BAD_SLOT;
                err_code = "BAD_TARGET";
            }
        }
    } else if (strcmp(cmd, "item") == 0) {
        if (arg_str && arg_str[0]) {
            int32_t iid = -1;
            int32_t nitems = lm->match.item_pool.num_items;
            if (lm->cfg.item_id_strs) {
                for (int32_t k = 0; k < nitems; k++) {
                    if (lm->cfg.item_id_strs[k] && strcmp(lm->cfg.item_id_strs[k], arg_str) == 0) { iid = k; break; }
                }
            }
            if (iid >= 0) {
                for (int32_t k = 0; k < SH_MATCH_HAND_SLOTS && res != SH_LIVE_OK; k++) {
                    if (!p->hand[k].active) {
                        ShMatchUnit u;
                        memset(&u, 0, sizeof(u));
                        u.uid = ++lm->match.next_uid;
                        u.chess_idx = (int16_t)iid;
                        u.r = -1; u.c = -1;
                        u.kind = SH_PIECE_ITEM;
                        u.active = 1u;
                        for (int32_t ei = 0; ei < SH_MATCH_MAX_EQUIP; ei++) u.items[ei] = -1;
                        p->hand[k] = u;
                        mark_dirty_seat(lm, seat, true);
                        res = SH_LIVE_OK;
                    }
                }
                if (res != SH_LIVE_OK) { res = SH_LIVE_ERR_HAND_FULL; err_code = "HAND_FULL"; }
            } else {
                res = SH_LIVE_ERR_BAD_SLOT;
                err_code = "BAD_TARGET";
            }
        }
    }
    (void)ls;
    lm_test_audit_record(lm, seat, cmd, args_json, now_ms, res == SH_LIVE_OK,
                         res == SH_LIVE_OK ? NULL : err_code);
    return res;
}

SH_API ShLiveErr sh_live_match_apply_test_cmd(ShLiveMatch *lm, int32_t seat,
                                              const char *cmd, const char *arg_str,
                                              int64_t arg_int, bool has_int,
                                              bool arg_bool, bool has_bool,
                                              int64_t now_ms) {
    return sh_live_match_apply_test_cmd_ex(lm, seat, cmd, arg_str, arg_int, has_int,
                                           arg_bool, has_bool, NULL, now_ms);
}
