/* src/core/live_match.c — Pure C23 Zero-Node Live Match Runtime & Native AI Bot
 *                         Turn Planner */

#include "stronghold/sh_live_match.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Constants & Defaults
 * ========================================================================= */

#define SH_LIVE_DEFAULT_MAX_ROUNDS       5
#define SH_LIVE_DEFAULT_NUM_BANDS        4
#define SH_LIVE_DEFAULT_NUM_SPS          4
#define SH_LIVE_DEFAULT_SNAP_HZ          10.0
#define SH_LIVE_DEFAULT_BATTLE_LIMIT_S   90.0
#define SH_LIVE_DEFAULT_MAX_TICKS_STEP   300
#define SH_LIVE_DEFAULT_INFO_CHECK_MS    3000
#define SH_LIVE_DEFAULT_BAND_DRAFT_MS    15000
#define SH_LIVE_DEFAULT_SP_DRAFT_MS      15000
#define SH_LIVE_DEFAULT_PREP_MS          45000
#define SH_LIVE_DEFAULT_COMBAT_LIMIT_MS  180000
#define SH_LIVE_DEFAULT_RESULT_MS        5000
#define SH_LIVE_EMIT_INIT_CAP            16384u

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
        case SH_PHASE_INFO_CHECK:  return "INFO_CHECK";
        case SH_PHASE_BAND_DRAFT:  return "BAND_DRAFT";
        case SH_PHASE_SP_DRAFT:    return "SP_DRAFT";
        case SH_PHASE_ROUND_START: return "ROUND_START";
        case SH_PHASE_PREP:        return "PREP";
        case SH_PHASE_COMBAT:      return "COMBAT";
        case SH_PHASE_SETTLE:      return "SETTLE";
        case SH_PHASE_RESULT:      return "RESULT";
        case SH_PHASE_ENDED:       return "ENDED";
        default:                   return "ENDED";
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

static void format_seat_field_id(char out[32], int32_t seat) {
    ShJsonBuf jb;
    jbuf_init(&jb, out, 32u);
    jbuf_char(&jb, 'f');
    jbuf_i64(&jb, seat);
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
    }
    if (pub) lm->dirty_public = true;
    lm->seq++;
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
        case SH_PHASE_SP_DRAFT:
            return ls->sp_id >= 0 ? "ready" : "deciding";
        case SH_PHASE_ROUND_START:
            return "acting";
        case SH_PHASE_PREP:
            return p->ready ? "ready" : "acting";
        case SH_PHASE_COMBAT:
            return (lm->battles[seat] && !lm->battles[seat]->finished) ? "combat" : "done";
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
 * Phase Transition Declarations
 * ========================================================================= */

static void enter_phase(ShLiveMatch *lm, ShMatchPhase next_phase, int64_t now_ms);
static void start_combat_phase(ShLiveMatch *lm, int64_t now_ms);

/* =========================================================================
 * Configuration & Lifecycle
 * ========================================================================= */

void sh_live_match_config_default(ShLiveMatchConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->match_id = 1u;
    cfg->seed = 1u;
    cfg->num_players = 1;
    cfg->max_rounds = SH_LIVE_DEFAULT_MAX_ROUNDS;
    cfg->boss_round = SH_LIVE_DEFAULT_MAX_ROUNDS;
    cfg->team_lp = 0;
    cfg->shared_boss_hp = 0.0;
    cfg->num_bands = SH_LIVE_DEFAULT_NUM_BANDS;
    cfg->num_sps = SH_LIVE_DEFAULT_NUM_SPS;
    cfg->snap_hz = SH_LIVE_DEFAULT_SNAP_HZ;
    cfg->battle_time_limit = SH_LIVE_DEFAULT_BATTLE_LIMIT_S;
    cfg->max_ticks_per_step = SH_LIVE_DEFAULT_MAX_TICKS_STEP;
    cfg->info_check_ms = SH_LIVE_DEFAULT_INFO_CHECK_MS;
    cfg->band_draft_ms = SH_LIVE_DEFAULT_BAND_DRAFT_MS;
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
    lm->cfg = *cfg;

    if (lm->cfg.max_rounds <= 0) lm->cfg.max_rounds = SH_LIVE_DEFAULT_MAX_ROUNDS;
    if (lm->cfg.boss_round < 0) lm->cfg.boss_round = lm->cfg.max_rounds;
    if (lm->cfg.num_bands <= 0) lm->cfg.num_bands = SH_LIVE_DEFAULT_NUM_BANDS;
    if (lm->cfg.num_sps <= 0) lm->cfg.num_sps = SH_LIVE_DEFAULT_NUM_SPS;
    if (lm->cfg.snap_hz <= 0.0) lm->cfg.snap_hz = SH_LIVE_DEFAULT_SNAP_HZ;
    if (lm->cfg.battle_time_limit <= 0.0) lm->cfg.battle_time_limit = SH_LIVE_DEFAULT_BATTLE_LIMIT_S;
    if (lm->cfg.info_check_ms <= 0) lm->cfg.info_check_ms = SH_LIVE_DEFAULT_INFO_CHECK_MS;
    if (lm->cfg.band_draft_ms <= 0) lm->cfg.band_draft_ms = SH_LIVE_DEFAULT_BAND_DRAFT_MS;
    if (lm->cfg.sp_draft_ms <= 0) lm->cfg.sp_draft_ms = SH_LIVE_DEFAULT_SP_DRAFT_MS;
    if (lm->cfg.prep_ms <= 0) lm->cfg.prep_ms = SH_LIVE_DEFAULT_PREP_MS;
    if (lm->cfg.combat_timeout_ms <= 0) lm->cfg.combat_timeout_ms = SH_LIVE_DEFAULT_COMBAT_LIMIT_MS;
    if (lm->cfg.result_ms <= 0) lm->cfg.result_ms = SH_LIVE_DEFAULT_RESULT_MS;

    ShMatchErr merr = sh_match_init(&lm->match, cfg->catalog,
                                    cfg->match_id, cfg->seed,
                                    cfg->num_players, cfg->player_ids,
                                    cfg->is_bot_flags, cfg->init_item_pool,
                                    cfg->banned_chess_flags);
    if (merr != SH_MATCH_OK) return map_match_err(merr);

    lm->match_seed = cfg->seed;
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

    lm->gd = cfg->gd;
    lm->shared_grid = cfg->shared_grid;
    lm->shared_wave = cfg->shared_wave;
    lm->boss_wave = cfg->boss_wave;
    lm->battle_pool = cfg->battle_pool;
    lm->state_delta = cfg->state_delta;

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

    if (cfg->mode_id && cfg->mode_id[0] != '\0') {
        copy_str_bounded(lm->mode_id, sizeof(lm->mode_id), cfg->mode_id);
    } else {
        copy_str_bounded(lm->mode_id, sizeof(lm->mode_id),
                         cfg->num_players == 1 ? "mode_single_funny" : "mode_coop_normal");
    }
    if (cfg->difficulty && cfg->difficulty[0] != '\0') {
        copy_str_bounded(lm->difficulty, sizeof(lm->difficulty), cfg->difficulty);
    } else {
        copy_str_bounded(lm->difficulty, sizeof(lm->difficulty),
                         cfg->num_players == 1 ? "FUNNY" : "NORMAL");
    }
    copy_str_bounded(lm->stage_id, sizeof(lm->stage_id),
                     (cfg->stage_id && cfg->stage_id[0] != '\0') ? cfg->stage_id : "act1autochess_m01");
    copy_str_bounded(lm->boss_id, sizeof(lm->boss_id),
                     (cfg->boss_id && cfg->boss_id[0] != '\0') ? cfg->boss_id : "boss_1");
    if (cfg->hidden_boss_id && cfg->hidden_boss_id[0] != '\0') {
        copy_str_bounded(lm->hidden_boss_id, sizeof(lm->hidden_boss_id), cfg->hidden_boss_id);
    } else {
        lm->hidden_boss_id[0] = '\0';
    }
    lm->hidden_round = (cfg->hidden_round > 0) ? cfg->hidden_round : (lm->max_rounds + 1);
    lm->setup_revision = 0;
    lm->paused = false;
    lm->match_started_ms = cfg->start_ms;
    lm->battle_seq = 0u;
    lm->b_start_pending = false;

    sh_wire_tracker_init(&lm->wire, 1.0, lm->cfg.snap_hz, cfg->start_ms);
    sh_ev_ring_init(&lm->events);

    lm->last_tick_ms = cfg->start_ms;
    enter_phase(lm, SH_PHASE_INFO_CHECK, cfg->start_ms);
    return SH_LIVE_OK;
}

void sh_live_match_deinit(ShLiveMatch *lm) {
    if (!lm) return;
    for (int32_t s = 0; s < SH_MAX_PLAYER_CAPACITY; s++) {
        if (lm->battles[s]) {
            sh_battle_destroy(lm->battles[s]);
            lm->battles[s] = NULL;
        }
    }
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

static void spawn_player_board_into_battle(const ShLiveMatch *lm, int32_t seat, ShBattle *b) {
    const ShMatchPlayer *p = &lm->match.players[seat];
    const ShMatchCatalog *cat = lm->match.catalog;

    int32_t active_bonds = __builtin_popcount(p->bond_active_mask);
    double bond_mul = 1.0 + 0.08 * (double)active_bonds;

    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        const ShMatchUnit *mu = &p->board[i];
        if (!mu->active || mu->kind != SH_PIECE_CHESS) continue;

        int32_t cid = mu->chess_idx;
        if (cid < 0 || cid >= cat->num_chess) continue;
        const ShChessDef *cdef = &cat->chess[cid];

        double star_hp_mul  = (mu->star >= 3) ? 3.0 : ((mu->star == 2) ? 1.8 : 1.0);
        double star_atk_mul = (mu->star >= 3) ? 2.2 : ((mu->star == 2) ? 1.5 : 1.0);
        double star_def_mul = 1.0 + 0.10 * (double)(mu->star > 0 ? mu->star - 1 : 0);

        double item_atk_mul = 1.0 + 0.15 * (double)mu->item_count;
        double item_hp_flat = 250.0 * (double)mu->item_count;

        ShUnitBase base;
        ShAttackProfile prof;
        ShSkill skill;
        const int32_t *rel_rc = NULL;
        int32_t rel_cnt = 0;
        int32_t def_id = cid + 1;
        bool ground = (cdef->position != 1u);

        const ShUnitDefEntry *gd_e = resolve_chess_def(lm, cid);
        if (gd_e) {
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

        base.max_hp = floor(base.max_hp * star_hp_mul * bond_mul + item_hp_flat);
        base.atk = floor(base.atk * star_atk_mul * bond_mul * item_atk_mul);
        base.def = floor(base.def * star_def_mul);

        int32_t slot = sh_battle_add_ally(b, 0, SH_KIND_OP,
                                          mu->r, mu->c, (ShDir)mu->dir, ground,
                                          &base, &prof,
                                          skill.enabled ? &skill : NULL,
                                          rel_rc, rel_cnt);
        if (slot >= 0) {
            b->units[slot].def_id = def_id;
        }
    }
}

static void start_combat_phase(ShLiveMatch *lm, int64_t now_ms) {
    bool is_boss = (lm->boss_round > 0 && lm->round == lm->boss_round);
    const ShGrid *grid = get_active_grid(lm);

    lm->phase = SH_PHASE_COMBAT;
    lm->match.phase = (uint32_t)SH_PHASE_COMBAT;
    lm->phase_started_ms = now_ms;
    lm->phase_deadline_ms = now_ms + lm->cfg.combat_timeout_ms;
    lm->last_tick_ms = now_ms;
    lm->combat_accum_ms = 0.0;
    lm->battle_seq++;
    lm->b_start_pending = true;

    sh_wire_tracker_init(&lm->wire, (double)lm->combat_speed, lm->cfg.snap_hz, now_ms);
    sh_ev_ring_clear(&lm->events);

    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (lm->battles[s]) {
            sh_battle_destroy(lm->battles[s]);
            lm->battles[s] = NULL;
        }
        ShLiveSeat *ls = &lm->seats[s];
        ls->battle_done = !seat_alive(lm, s);
        ls->last_snap_tick = -999999;
        ls->last_sync_tick = -999999;
        ls->emitted_unit_count = 0;
        ls->prev_killed = 0;
        ls->prev_leaked = 0;
        ls->prev_boss_hp = lm->shared_boss_hp;

        if (!seat_alive(lm, s)) continue;

        ShBattleConfig bcfg;
        sh_battle_config_default(&bcfg);
        uint32_t salt_seed = lm->match_seed ^ ((uint32_t)lm->round * UINT32_C(2654435761))
                                            ^ ((uint32_t)(s + 1) * UINT32_C(2246822519));
        bcfg.seed = salt_seed ? salt_seed : 1u;
        bcfg.kind = is_boss ? SH_BATTLE_BOSS : SH_BATTLE_NORMAL;
        bcfg.time_limit = lm->cfg.battle_time_limit;
        bcfg.has_shared_boss = is_boss;
        bcfg.shared_boss_hp = lm->shared_boss_hp;
        bcfg.shared_boss_max_hp = lm->shared_boss_max_hp;

        ShBattle *b = sh_battle_create(&bcfg);
        if (!b) continue;
        sh_battle_reserve(b, 64, 16, 32, 32);

        if (grid) {
            sh_battle_attach_shared_grid(b, grid);
        }

        sh_battle_add_player(b, (int32_t)lm->match.players[s].player_id, 0, false, true);
        spawn_player_board_into_battle(lm, s, b);

        if (lm->cfg.wave_fn) {
            lm->cfg.wave_fn(lm->cfg.wave_ctx, lm->round, is_boss, s, b);
        } else if (is_boss && lm->boss_wave) {
            sh_battle_attach_shared_wave(b, lm->boss_wave);
        } else if (lm->cfg.round_waves && lm->round >= 1 &&
                   lm->round <= lm->cfg.round_wave_count &&
                   lm->cfg.round_waves[lm->round - 1] != NULL) {
            sh_battle_attach_shared_wave(b, lm->cfg.round_waves[lm->round - 1]);
        } else if (!is_boss && lm->shared_wave) {
            sh_battle_attach_shared_wave(b, lm->shared_wave);
        } else {
            build_default_wave(lm, b, lm->round, is_boss);
        }

        sh_battle_start(b);
        lm->battles[s] = b;
        ls->prev_boss_hp = b->shared_boss_hp;
    }

    lm->dirty_public = true;
    mark_dirty_all_priv(lm);
    lm->seq++;
}

static void enter_phase(ShLiveMatch *lm, ShMatchPhase next_phase, int64_t now_ms) {
    lm->phase = next_phase;
    lm->match.phase = (uint32_t)next_phase;
    lm->phase_started_ms = now_ms;

    switch (next_phase) {
        case SH_PHASE_INFO_CHECK:
            clear_all_ready(lm);
            lm->phase_deadline_ms = now_ms + lm->cfg.info_check_ms;
            break;
        case SH_PHASE_BAND_DRAFT:
            clear_all_ready(lm);
            lm->phase_deadline_ms = now_ms + lm->cfg.band_draft_ms;
            break;
        case SH_PHASE_SP_DRAFT:
            clear_all_ready(lm);
            lm->phase_deadline_ms = now_ms + lm->cfg.sp_draft_ms;
            break;
        case SH_PHASE_ROUND_START:
            clear_all_ready(lm);
            lm->phase_deadline_ms = now_ms;
            break;
        case SH_PHASE_PREP:
            clear_all_ready(lm);
            lm->phase_deadline_ms = now_ms + lm->cfg.prep_ms;
            break;
        case SH_PHASE_COMBAT:
            start_combat_phase(lm, now_ms);
            return;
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

static ShLiveErr equip_item_impl(ShLiveMatch *lm, int32_t seat, uint32_t item_uid, uint32_t target_uid) {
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
    if (target->item_count >= SH_MATCH_MAX_EQUIP) {
        return SH_LIVE_ERR_EQUIP_FULL;
    }

    target->items[target->item_count++] = item->chess_idx;
    clear_match_unit_slot(item);
    lm->seats[seat].items_equipped++;
    sh_match_recalc_bonds(&lm->match, seat);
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
        if (target < 0 || target >= lm->match.num_players) return SH_LIVE_ERR_INVALID_SEAT;
        ls->watch_seat = target;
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

    if (cmd->type == SH_CMD_LEAVE) {
        ls->left = true;
        ls->connected = false;
        if (ls->eliminated_round == 0) ls->eliminated_round = lm->round;
        p->eliminated = 1;
        p->ready = 1;
        if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
        mark_dirty_seat(lm, seat, true);
        if (count_alive_seats(lm) == 0 && lm->phase < SH_PHASE_RESULT) {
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
            if (cmd->slot < 0 || cmd->slot >= lm->cfg.num_bands) return SH_LIVE_ERR_BAD_SLOT;
            ls->band_id = cmd->slot;
            p->ready = 1;
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            if (lm->phase == SH_PHASE_BAND_DRAFT && all_alive_humans_picked_band(lm)) {
                sh_live_match_run_bots(lm, now_ms);
                if (all_alive_seats_picked_band(lm)) {
                    enter_phase(lm, SH_PHASE_SP_DRAFT, now_ms);
                }
            }
            return SH_LIVE_OK;
        }

        case SH_CMD_PICK_SP: {
            if (lm->phase != SH_PHASE_SP_DRAFT) return SH_LIVE_ERR_WRONG_PHASE;
            if (cmd->slot < 0 || cmd->slot >= lm->cfg.num_sps) return SH_LIVE_ERR_BAD_SLOT;
            ls->sp_id = cmd->slot;
            p->ready = 1;
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            if (all_alive_humans_picked_sp(lm)) {
                sh_live_match_run_bots(lm, now_ms);
                if (all_alive_seats_picked_sp(lm)) {
                    enter_phase(lm, SH_PHASE_ROUND_START, now_ms);
                }
            }
            return SH_LIVE_OK;
        }

        case SH_CMD_PICK_CHOICE: {
            if (lm->phase == SH_PHASE_SP_DRAFT) {
                if (cmd->slot < 0) return SH_LIVE_ERR_BAD_SLOT;
                int32_t sp_pick = (lm->cfg.num_sps > 0) ? (cmd->slot % lm->cfg.num_sps) : cmd->slot;
                ls->sp_id = sp_pick;
                p->ready = 1;
                if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
                mark_dirty_seat(lm, seat, true);
                if (all_alive_humans_picked_sp(lm)) {
                    sh_live_match_run_bots(lm, now_ms);
                    if (all_alive_seats_picked_sp(lm)) {
                        enter_phase(lm, SH_PHASE_ROUND_START, now_ms);
                    }
                }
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

        case SH_CMD_SHOP_REFRESH: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            bool keep_frozen = (cmd->value > 0) || (p->shop_frozen != 0);
            if (!keep_frozen) {
                for (int32_t i = 0; i < SH_MATCH_SHOP_SLOTS; i++) {
                    if (p->shop[i].locked && !p->shop[i].bought) {
                        keep_frozen = true;
                        break;
                    }
                }
            }
            int32_t gold_before = p->gold;
            ShMatchErr err = sh_match_shop_refresh(&lm->match, seat, keep_frozen, false);
            if (err != SH_MATCH_OK) return map_match_err(err);
            ls->refreshes++;
            if (gold_before > p->gold) ls->gold_spent += (gold_before - p->gold);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, false);
            return SH_LIVE_OK;
        }

        case SH_CMD_SHOP_BUY: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t gold_before = p->gold;
            int32_t elites_before = count_elite_units_p(p);
            ShMatchErr err = sh_match_shop_buy(&lm->match, seat, cmd->slot);
            if (err != SH_MATCH_OK) return map_match_err(err);
            if (gold_before > p->gold) ls->gold_spent += (gold_before - p->gold);
            if (count_elite_units_p(p) > elites_before) ls->merges++;
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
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
            ShMatchErr err = sh_match_sell(&lm->match, seat, cmd->uid);
            if (err == SH_MATCH_ERR_BAD_TARGET) {
                /* Also support selling unequipped item pieces in hand/bench */
                int32_t area = -1;
                ShMatchUnit *it = find_seat_unit(p, cmd->uid, &area);
                if (it && it->kind == SH_PIECE_ITEM && area != 0) {
                    int16_t iid = it->chess_idx;
                    clear_match_unit_slot(it);
                    if (iid >= 0 && iid < lm->match.item_pool.num_items) {
                        sh_item_pool_on_remove(&lm->match.item_pool, iid);
                    }
                    p->gold += 1;
                    if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
                    mark_dirty_seat(lm, seat, true);
                    return SH_LIVE_OK;
                }
            }
            if (err != SH_MATCH_OK) return map_match_err(err);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_BUY_XP: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t gold_before = p->gold;
            ShMatchErr err = sh_match_buy_xp(&lm->match, seat);
            if (err != SH_MATCH_OK) return map_match_err(err);
            if (gold_before > p->gold) ls->gold_spent += (gold_before - p->gold);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_PLACE_UNIT: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            ShMatchErr err = sh_match_place_unit(&lm->match, seat, cmd->uid,
                                                 cmd->r, cmd->c, cmd->dir);
            if (err != SH_MATCH_OK) return map_match_err(err);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_MOVE_UNIT: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            int32_t src_area = -1;
            ShMatchUnit *src = find_seat_unit(p, cmd->uid, &src_area);
            ShMatchErr err;
            if (src && src_area != 0 && cmd->r >= 0 && cmd->c >= 0) {
                err = sh_match_place_unit(&lm->match, seat, cmd->uid,
                                          cmd->r, cmd->c, cmd->dir);
            } else {
                err = sh_match_move_unit(&lm->match, seat, cmd->uid,
                                         cmd->r, cmd->c, cmd->dir);
            }
            if (err != SH_MATCH_OK) return map_match_err(err);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_RECALL_UNIT: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            ShMatchErr err = sh_match_move_unit(&lm->match, seat, cmd->uid,
                                                -1, -1, SH_DIR_RIGHT);
            if (err != SH_MATCH_OK) return map_match_err(err);
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_EQUIP_ITEM: {
            if (lm->phase != SH_PHASE_PREP) return SH_LIVE_ERR_WRONG_PHASE;
            ShLiveErr err = equip_item_impl(lm, seat, cmd->uid, cmd->target_uid);
            if (err != SH_LIVE_OK) return err;
            if (cmd->rid > 0u) lm->last_ack[seat] = cmd->rid;
            mark_dirty_seat(lm, seat, true);
            return SH_LIVE_OK;
        }

        case SH_CMD_READY: {
            if (lm->phase != SH_PHASE_INFO_CHECK && lm->phase != SH_PHASE_BAND_DRAFT &&
                lm->phase != SH_PHASE_SP_DRAFT && lm->phase != SH_PHASE_PREP) {
                return SH_LIVE_ERR_WRONG_PHASE;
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
        slice_eq(p, n, "g.band") || slice_eq(p, n, "g.bandLock")) return SH_CMD_PICK_BAND;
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
    if (slice_eq(p, n, "g.ready") || slice_eq(p, n, "g.infoReady")) return SH_CMD_READY;
    if (slice_eq(p, n, "g.setSpeed") || slice_eq(p, n, "g.speed") || slice_eq(p, n, "g.speedVote")) return SH_CMD_SET_SPEED;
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

    ShJsonScan sc = { json, json + len };
    jscan_ws(&sc);
    if (sc.p >= sc.end || *sc.p != '{') return SH_LIVE_ERR_BAD_JSON;
    sc.p++;
    jscan_ws(&sc);
    if (sc.p >= sc.end) return SH_LIVE_ERR_BAD_JSON;
    if (*sc.p == '}') return SH_LIVE_ERR_BAD_CMD;

    bool has_value_field = false;
    bool is_speed_vote = false;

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
            if (slice_eq(vptr, vlen, "g.speedVote")) is_speed_vote = true;
            out_cmd->type = parse_cmd_type(vptr, vlen);
        } else if (slice_eq(kptr, klen, "rid")) {
            int64_t v = 0;
            if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
            if (v > 0) out_cmd->rid = (uint32_t)v;
        } else if (slice_eq(kptr, klen, "slot") || slice_eq(kptr, klen, "idx") ||
                   slice_eq(kptr, klen, "index") || slice_eq(kptr, klen, "band") ||
                   slice_eq(kptr, klen, "bandId") || slice_eq(kptr, klen, "sp") ||
                   slice_eq(kptr, klen, "spId") || slice_eq(kptr, klen, "choice") ||
                   slice_eq(kptr, klen, "choiceId") || slice_eq(kptr, klen, "targetSeat") ||
                   slice_eq(kptr, klen, "fieldId")) {
            if (*sc.p == '"') {
                const char *vptr = NULL;
                size_t vlen = 0u;
                if (!jscan_string(&sc, &vptr, &vlen)) return SH_LIVE_ERR_BAD_JSON;
                int32_t parsed = -1;
                if (parse_trailing_int_slice(vptr, vlen, &parsed)) {
                    out_cmd->slot = parsed;
                } else if (vlen > 0u && (slice_eq(kptr, klen, "bandId") || slice_eq(kptr, klen, "band") ||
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
        } else if (slice_eq(kptr, klen, "targetUid") || slice_eq(kptr, klen, "target") ||
                   slice_eq(kptr, klen, "toUid")) {
            int64_t v = 0;
            if (!jscan_int64(&sc, &v)) return SH_LIVE_ERR_BAD_JSON;
            if (v >= 0) out_cmd->target_uid = (uint32_t)v;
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
                    } else if (slice_eq(nk, nkl, "area")) {
                        const char *av = NULL;
                        size_t avl = 0u;
                        if (!jscan_string(&sc, &av, &avl)) return SH_LIVE_ERR_BAD_JSON;
                        if (slice_eq(av, avl, "hand") || slice_eq(av, avl, "temp")) {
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
        } else if (slice_eq(kptr, klen, "speed") || slice_eq(kptr, klen, "locked") ||
                   slice_eq(kptr, klen, "lock") || slice_eq(kptr, klen, "freeze") ||
                   slice_eq(kptr, klen, "ready") || slice_eq(kptr, klen, "value") ||
                   slice_eq(kptr, klen, "agree")) {
            has_value_field = true;
            if ((size_t)(sc.end - sc.p) >= 4u && memcmp(sc.p, "true", 4u) == 0) {
                sc.p += 4;
                out_cmd->value = 1;
            } else if ((size_t)(sc.end - sc.p) >= 5u && memcmp(sc.p, "false", 5u) == 0) {
                sc.p += 5;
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
    if (is_speed_vote) {
        out_cmd->value = (out_cmd->value > 0) ? 2 : 1;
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

static void build_bot_route_model(ShLiveMatch *lm, const ShGrid *grid, ShBotModel *model) {
    memset(model, 0, sizeof(*model));
    bool is_boss = (lm->boss_round > 0 && lm->round == lm->boss_round);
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
        /* Standard 4-lane routes from col 10 -> goal (SH_BOARD_R0, SH_BOARD_C0) */
        for (int32_t r = SH_BOARD_R0; r <= SH_BOARD_R1 && model->route_count < 4; r++) {
            int16_t tiles[SH_TILES];
            int32_t tcnt = build_route_tiles_from_grid(grid, r, SH_BOARD_C1,
                                                       SH_BOARD_R0, SH_BOARD_C0, true, tiles);
            sh_bot_route_init(&model->routes[model->route_count++], false, 1.0, tiles, tcnt);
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
    if (cid >= 0 && cid < lm->match.catalog->num_chess) {
        const ShChessDef *def = &lm->match.catalog->chess[cid];
        tier = def->tier;
        for (int32_t k = 0; k < def->bond_count && k < 4; k++) {
            uint8_t b = def->bonds[k];
            if (b < SH_MATCH_MAX_BONDS && p->bond_counts[b] > 0) {
                bond_bonus += 15;
            }
        }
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
                equip_item_impl(lm, seat, arr[i].uid, best_uid);
            }
        }
    }
}

static bool bot_find_open_tile(const ShMatchPlayer *p, const ShGrid *grid,
                               bool ranged, int32_t *out_r, int32_t *out_c) {
    /* Melee prefers front cols (7..4), ranged prefers mid/back cols (3..6) */
    static const int32_t melee_cols[7]  = { 7, 6, 8, 5, 4, 9, 3 };
    static const int32_t ranged_cols[7] = { 4, 5, 3, 6, 7, 8, 9 };
    const int32_t *cols = ranged ? ranged_cols : melee_cols;

    for (int32_t ci = 0; ci < 7; ci++) {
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

static void bot_deploy_strongest_and_refine(ShLiveMatch *lm, int32_t seat) {
    ShMatchPlayer *p = &lm->match.players[seat];
    const ShGrid *grid = get_active_grid(lm);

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
            if (!bot_find_open_tile(p, grid, chess_is_ranged(lm, best_cid), &tr, &tc)) break;
            if (sh_match_place_unit(&lm->match, seat, best_uid, tr, tc, SH_DIR_RIGHT) != SH_MATCH_OK) {
                break;
            }
        } else {
            /* Swap with weakest board unit if strictly stronger */
            int32_t weak_idx = -1;
            int32_t weak_pow = best_pow;
            for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
                const ShMatchUnit *bu = &p->board[bi];
                if (!bu->active || bu->kind != SH_PIECE_CHESS) continue;
                int32_t pw = bot_unit_power(lm, p, bu);
                if (pw < weak_pow) {
                    weak_pow = pw;
                    weak_idx = bi;
                }
            }
            if (weak_idx < 0) break;
            int32_t tr = p->board[weak_idx].r;
            int32_t tc = p->board[weak_idx].c;
            if (sh_match_place_unit(&lm->match, seat, best_uid, tr, tc, SH_DIR_RIGHT) != SH_MATCH_OK) {
                break;
            }
        }
    }

    /* 2. Equip any loose items onto strongest board units */
    bot_equip_loose_items(lm, seat);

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
            sh_match_recalc_bonds(&lm->match, seat);
        }
    }
}

static void bot_prep_turn(ShLiveMatch *lm, int32_t seat) {
    ShMatchPlayer *p = &lm->match.players[seat];
    const ShMatchCatalog *cat = lm->match.catalog;

    /* Determine interest floor: preserve 10/20/30 gold once squad has core units */
    int32_t target_board = lm->round + 1;
    if (target_board > p->deploy_cap) target_board = p->deploy_cap;
    int32_t interest_step = cat->interest_step > 0 ? cat->interest_step : 10;
    int32_t gold_floor = 0;
    if (lm->round >= 2 && count_board_units_p(p) >= target_board && p->hp > 10) {
        int32_t desired_tier = (lm->round >= 4) ? 2 : 1;
        gold_floor = desired_tier * interest_step;
    }

    /* 1. Buy XP when level lags behind round and gold permits */
    while (p->level < SH_MAX_TIERS && p->level < lm->round + 1) {
        int32_t xp_cost = (cat->xp_per_buy > 0 && cat->xp_to_level[p->level + 1] > 0)
                              ? cat->xp_cost
                              : p->upgrade_price;
        if (p->gold - xp_cost < gold_floor && count_board_units_p(p) > 0) break;
        int32_t g0 = p->gold;
        if (sh_match_buy_xp(&lm->match, seat) != SH_MATCH_OK) break;
        if (g0 > p->gold) lm->seats[seat].gold_spent += (g0 - p->gold);
    }

    /* 2. Shop buy & refresh loop */
    int32_t max_refreshes = 3;
    for (int32_t ref = 0; ref <= max_refreshes; ref++) {
        /* Buy best shop cards while affordable */
        for (int32_t buy_iter = 0; buy_iter < SH_MATCH_SHOP_SLOTS; buy_iter++) {
            int32_t best_slot = -1;
            int32_t best_score = 0;

            int32_t cur_board = count_board_units_p(p);
            int32_t cur_melee = 0;
            for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
                if (p->board[bi].active && !chess_is_ranged(lm, p->board[bi].chess_idx)) cur_melee++;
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

                    score = 15 + (int32_t)def->tier * 12;
                    if (owned1 >= 2) score += 130;      /* immediate 3-of-a-kind star-up! */
                    else if (owned1 == 1) score += 45;  /* forms a pair */
                    if (owned2 >= 2 && owned1 >= 2) score += 150; /* cascading 3-star! */

                    /* Bond synergy */
                    for (int32_t bk = 0; bk < def->bond_count && bk < 4; bk++) {
                        uint8_t b = def->bonds[bk];
                        if (b < SH_MATCH_MAX_BONDS) {
                            if (p->bond_counts[b] > 0) score += 20;
                            if (b < cat->num_bonds && cat->bonds[b].threshold_cnt > 0 &&
                                p->bond_counts[b] + 1 == cat->bonds[b].thresholds[0]) {
                                score += 30;
                            }
                        }
                    }

                    /* Frontline blocker priority */
                    if (cur_melee < 2 && !chess_is_ranged(lm, s->chess_idx)) score += 25;

                    /* Enforce gold floor unless completing a merge or filling board */
                    bool urgent = (owned1 >= 2) || (cur_board < target_board);
                    if (!urgent && (p->gold - s->price) < gold_floor) continue;
                } else if (s->kind == SH_SLOT_ITEM) {
                    if (cur_board > 0 && (p->gold - s->price) >= gold_floor + 2) {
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
            if (sh_match_shop_buy(&lm->match, seat, best_slot) != SH_MATCH_OK) break;
            if (g0 > p->gold) lm->seats[seat].gold_spent += (g0 - p->gold);
            if (count_elite_units_p(p) > e0) lm->seats[seat].merges++;
        }

        /* Refresh if worthwhile and within gold floor */
        int32_t ref_cost = (p->free_refreshes > 0) ? 0 : cat->refresh_price;
        bool need_units = count_board_units_p(p) < target_board;
        if (ref < max_refreshes &&
            (p->gold - ref_cost >= gold_floor + 2 || (need_units && p->gold >= ref_cost + 1))) {
            int32_t g0 = p->gold;
            if (sh_match_shop_refresh(&lm->match, seat, false, false) != SH_MATCH_OK) break;
            lm->seats[seat].refreshes++;
            if (g0 > p->gold) lm->seats[seat].gold_spent += (g0 - p->gold);
        } else {
            break;
        }
    }

    /* 3. Deploy strongest units, equip items, and run sh_bot_refine_formation */
    bot_deploy_strongest_and_refine(lm, seat);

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
        if (!p->is_bot || !seat_alive(lm, s)) continue;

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
                    ls->band_id = sh_rng_int(&lm->match.rng_misc, lm->cfg.num_bands);
                    p->ready = 1;
                    mark_dirty_seat(lm, s, true);
                    acted++;
                }
                break;

            case SH_PHASE_SP_DRAFT:
                if (ls->sp_id < 0) {
                    ls->sp_id = sh_rng_int(&lm->match.rng_misc, lm->cfg.num_sps);
                    p->ready = 1;
                    mark_dirty_seat(lm, s, true);
                    acted++;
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
    jbuf_char(jb, '[');
    int32_t nb = lm->match.catalog ? lm->match.catalog->num_bonds : 0;
    if (nb > SH_MATCH_MAX_BONDS) nb = SH_MATCH_MAX_BONDS;
    bool first_b = true;
    for (int32_t b = 0; b < nb; b++) {
        uint8_t cnt = p->bond_counts[b];
        bool active = (p->bond_active_mask & (UINT32_C(1) << (uint32_t)b)) != 0u;
        if (cnt == 0 && !active) continue;
        if (active_only && !active) continue;
        if (!first_b) jbuf_char(jb, ',');
        first_b = false;

        char btmp[32];
        const char *bid_str = resolve_bond_id_str(lm, b, btmp);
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
        JBUF_LIT(jb, ",\"layers\":0");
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

static void emit_piece_obj(ShJsonBuf *jb, const ShLiveMatch *lm, const ShMatchUnit *u, bool include_pos) {
    const ShMatchCatalog *cat = lm->match.catalog;
    bool is_item = (u->kind == SH_PIECE_ITEM);
    char id_tmp[32];
    const char *id_str = is_item
                             ? resolve_item_id_str(lm, u->chess_idx, id_tmp)
                             : resolve_chess_id_str(lm, u->chess_idx, id_tmp);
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
            jbuf_u64(jb, (uint64_t)u->uid * 10u + (uint64_t)(k + 1));
            JBUF_LIT(jb, ",\"id\":");
            jbuf_str(jb, iid_str);
            JBUF_LIT(jb, ",\"itemIdx\":");
            jbuf_i64(jb, u->items[k]);
            jbuf_char(jb, '}');
        }
    }
    JBUF_LIT(jb, "],\"count\":1,\"ownerUid\":null}");
}

static void emit_unit_array(ShJsonBuf *jb, const ShLiveMatch *lm,
                            const ShMatchUnit *arr, int32_t cap,
                            bool include_pos, int32_t min_padded_len) {
    jbuf_char(jb, '[');
    int32_t emitted = 0;
    for (int32_t i = 0; i < cap; i++) {
        const ShMatchUnit *u = &arr[i];
        if (!u->active) continue;
        if (emitted > 0) jbuf_char(jb, ',');
        emit_piece_obj(jb, lm, u, include_pos);
        emitted++;
    }
    while (emitted < min_padded_len) {
        if (emitted > 0) jbuf_char(jb, ',');
        JBUF_LIT(jb, "null");
        emitted++;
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
    bool is_boss_round = (lm->boss_round > 0 && lm->round == lm->boss_round);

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
    JBUF_LIT(&jb, ",\"experimental\":{},\"stageId\":");
    jbuf_str(&jb, lm->stage_id);
    JBUF_LIT(&jb, ",\"setupRevision\":");
    jbuf_i64(&jb, lm->setup_revision);
    JBUF_LIT(&jb, ",\"rerollVote\":null,\"kickVote\":null");

    /* speedVote: { agreed, voters, ids, need, next, on, speed } */
    int32_t human_voters = 0;
    int32_t agreed_cnt = 0;
    bool speed_on = (lm->combat_speed > 1);
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        if (!lm->match.players[s].is_bot) human_voters++;
    }
    bool count_all_alive = (human_voters == 0);
    int32_t voters = count_all_alive ? count_alive_seats(lm) : human_voters;
    if (voters < 1) voters = 1;
    int32_t need = (voters <= 1) ? 1 : ((voters / 2) + 1);
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        if (!count_all_alive && lm->match.players[s].is_bot) continue;
        if (lm->seats[s].speed_vote) agreed_cnt++;
    }
    if (speed_on && agreed_cnt == 0) agreed_cnt = voters;

    JBUF_LIT(&jb, ",\"speedVote\":{\"agreed\":");
    jbuf_i64(&jb, agreed_cnt);
    JBUF_LIT(&jb, ",\"voters\":");
    jbuf_i64(&jb, voters);
    JBUF_LIT(&jb, ",\"ids\":[");
    bool first_vid = true;
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        if (!count_all_alive && lm->match.players[s].is_bot) continue;
        if (lm->seats[s].speed_vote || (speed_on && agreed_cnt == voters)) {
            if (!first_vid) jbuf_char(&jb, ',');
            first_vid = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
    }
    JBUF_LIT(&jb, "],\"need\":");
    jbuf_i64(&jb, need);
    JBUF_LIT(&jb, ",\"next\":false,\"on\":");
    jbuf_bool(&jb, speed_on);
    JBUF_LIT(&jb, ",\"speed\":");
    jbuf_i64(&jb, lm->combat_speed > 1 ? lm->combat_speed : 2);
    jbuf_char(&jb, '}');

    /* factions, disabledBonds, drawnDisabledBonds, bannedChess */
    JBUF_LIT(&jb, ",\"factions\":[],\"disabledBonds\":[");
    int32_t nb = lm->match.catalog ? lm->match.catalog->num_bonds : 0;
    if (nb > SH_MATCH_MAX_BONDS) nb = SH_MATCH_MAX_BONDS;
    bool first_db = true;
    for (int32_t b = 0; b < nb; b++) {
        if ((lm->match.disabled_bond_mask & (UINT32_C(1) << (uint32_t)b)) == 0u) continue;
        if (!first_db) jbuf_char(&jb, ',');
        first_db = false;
        char btmp[32];
        jbuf_str(&jb, resolve_bond_id_str(lm, b, btmp));
    }
    JBUF_LIT(&jb, "],\"drawnDisabledBonds\":[");
    first_db = true;
    for (int32_t b = 0; b < nb; b++) {
        if ((lm->match.disabled_bond_mask & (UINT32_C(1) << (uint32_t)b)) == 0u) continue;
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
    jbuf_i64(&jb, lm->hidden_round);
    JBUF_LIT(&jb, ",\"bossPairs\":null,\"spRound\":");
    jbuf_bool(&jb, lm->phase == SH_PHASE_SP_DRAFT);
    JBUF_LIT(&jb, ",\"combatMode\":\"server\",\"localReplica\":false,\"paused\":");
    jbuf_bool(&jb, lm->paused);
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

    /* revival object */
    JBUF_LIT(&jb, ",\"revival\":{\"enabled\":false,\"cost\":20,\"minDonorLp\":10,\"windowOpen\":false,\"deadline\":0,\"matchId\":");
    jbuf_str(&jb, mid_str);
    JBUF_LIT(&jb, ",\"round\":");
    jbuf_i64(&jb, lm->round);
    JBUF_LIT(&jb, ",\"eligible\":[]}");

    /* players[] */
    JBUF_LIT(&jb, ",\"players\":[");
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (s > 0) jbuf_char(&jb, ',');
        const ShMatchPlayer *p = &lm->match.players[s];
        const ShLiveSeat *ls = &lm->seats[s];
        bool alive = (!p->eliminated && !ls->left);
        char fid[32];
        format_seat_field_id(fid, s);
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
        JBUF_LIT(&jb, ",\"revivalUnavailableReason\":null,\"lp\":");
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
        JBUF_LIT(&jb, ",\"bondPlan\":null,\"shopLevel\":");
        jbuf_i64(&jb, p->level);
        JBUF_LIT(&jb, ",\"level\":");
        jbuf_i64(&jb, p->level);
        JBUF_LIT(&jb, ",\"gold\":");
        jbuf_i64(&jb, p->gold);
        JBUF_LIT(&jb, ",\"boardCount\":");
        jbuf_i64(&jb, count_board_units_p(p));
        JBUF_LIT(&jb, ",\"ready\":");
        jbuf_bool(&jb, p->ready != 0);
        JBUF_LIT(&jb, ",\"bonds\":");
        if (alive || ls->pending_death) emit_bond_array(&jb, lm, p, false, false);
        else JBUF_LIT(&jb, "[]");
        JBUF_LIT(&jb, ",\"fieldId\":");
        jbuf_str(&jb, fid);
        JBUF_LIT(&jb, ",\"status\":");
        jbuf_str(&jb, seat_status_str(lm, s));
        JBUF_LIT(&jb, ",\"autoplay\":");
        jbuf_bool(&jb, ls->autoplay);
        JBUF_LIT(&jb, ",\"winStreak\":");
        jbuf_i64(&jb, p->win_streak);
        JBUF_LIT(&jb, ",\"loseStreak\":");
        jbuf_i64(&jb, p->lose_streak);
        JBUF_LIT(&jb, ",\"kills\":");
        jbuf_i64(&jb, ls->total_kills);
        JBUF_LIT(&jb, ",\"leaks\":");
        jbuf_i64(&jb, ls->total_leaks);
        JBUF_LIT(&jb, ",\"bossDmg\":");
        jbuf_i64(&jb, lm_round_i64(ls->total_boss_dmg));
        jbuf_char(&jb, '}');
    }
    jbuf_char(&jb, ']');

    /* fields[] */
    JBUF_LIT(&jb, ",\"fields\":[");
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (s > 0) jbuf_char(&jb, ',');
        char fid[32];
        format_seat_field_id(fid, s);
        const ShBattle *b = lm->battles[s];
        bool live = (lm->phase == SH_PHASE_COMBAT && b != NULL && !b->finished);
        const char *fkind = is_boss_round ? "boss" : "normal";
        double gt = b ? b->time : 0.0;
        int32_t killed = b ? b->killed : 0;
        int32_t total = b ? b->total : 0;
        int32_t leaks = b ? b->leaked_count : 0;
        int32_t resolved = killed + leaks;
        bool done = b ? b->finished : (lm->phase != SH_PHASE_COMBAT);

        JBUF_LIT(&jb, "{\"fieldId\":");
        jbuf_str(&jb, fid);
        JBUF_LIT(&jb, ",\"kind\":");
        jbuf_str(&jb, fkind);
        JBUF_LIT(&jb, ",\"players\":[");
        jbuf_str(&jb, lm->player_ids[s]);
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
    jbuf_char(&jb, ']');

    /* Conditional bossHp on boss round */
    if (is_boss_round) {
        JBUF_LIT(&jb, ",\"bossHp\":{\"hp\":");
        jbuf_i64(&jb, lm_round_i64(lm->shared_boss_hp > 0.0 ? lm->shared_boss_hp : 0.0));
        JBUF_LIT(&jb, ",\"max\":");
        jbuf_i64(&jb, lm_round_i64(lm->shared_boss_max_hp));
        jbuf_char(&jb, '}');
    }

    /* Conditional draft object during BAND_DRAFT */
    if (lm->phase == SH_PHASE_BAND_DRAFT) {
        int32_t turn_seat = -1;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (seat_alive(lm, s) && lm->seats[s].band_id < 0) {
                turn_seat = s;
                break;
            }
        }
        JBUF_LIT(&jb, ",\"draft\":{\"order\":[");
        bool first_o = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (!seat_alive(lm, s)) continue;
            if (!first_o) jbuf_char(&jb, ',');
            first_o = false;
            jbuf_str(&jb, lm->player_ids[s]);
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
            JBUF_LIT(&jb, ":1");
        }
        JBUF_LIT(&jb, "},\"turnDeadline\":");
        jbuf_i64(&jb, lm->phase_deadline_ms);
        JBUF_LIT(&jb, ",\"turnSeconds\":");
        jbuf_f3(&jb, (double)lm->cfg.band_draft_ms / 1000.0);
        JBUF_LIT(&jb, ",\"untimed\":false,\"concurrent\":true}");
    }

    /* Conditional sp object during SP_DRAFT */
    if (lm->phase == SH_PHASE_SP_DRAFT) {
        int32_t turn_seat = -1;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (seat_alive(lm, s) && lm->seats[s].sp_id < 0) {
                turn_seat = s;
                break;
            }
        }
        int32_t n_sps = lm->cfg.num_sps > 0 ? lm->cfg.num_sps : SH_LIVE_DEFAULT_NUM_SPS;
        if (n_sps > 16) n_sps = 16;

        JBUF_LIT(&jb, ",\"sp\":{\"family\":\"standard\",\"name\":\"SP Draft\",\"desc\":\"\",\"eventId\":\"sp_event_1\",\"cards\":[");
        for (int32_t k = 0; k < n_sps; k++) {
            if (k > 0) jbuf_char(&jb, ',');
            char sp_id[24];
            ShJsonBuf sjb;
            jbuf_init(&sjb, sp_id, sizeof(sp_id));
            JBUF_LIT(&sjb, "sp_");
            jbuf_i64(&sjb, k);
            jbuf_finish(&sjb);
            JBUF_LIT(&jb, "{\"idx\":");
            jbuf_i64(&jb, k);
            JBUF_LIT(&jb, ",\"id\":");
            jbuf_str(&jb, sp_id);
            JBUF_LIT(&jb, ",\"kind\":\"effect\",\"name\":");
            jbuf_str(&jb, sp_id);
            JBUF_LIT(&jb, ",\"desc\":\"\",\"soldOut\":false}");
        }
        JBUF_LIT(&jb, "],\"order\":[");
        bool first_o = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (!seat_alive(lm, s)) continue;
            if (!first_o) jbuf_char(&jb, ',');
            first_o = false;
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "],\"turn\":");
        if (turn_seat >= 0) jbuf_str(&jb, lm->player_ids[turn_seat]);
        else JBUF_LIT(&jb, "null");
        JBUF_LIT(&jb, ",\"picks\":{");
        bool first_pk = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (lm->seats[s].sp_id < 0) continue;
            if (!first_pk) jbuf_char(&jb, ',');
            first_pk = false;
            jbuf_str(&jb, lm->player_ids[s]);
            jbuf_char(&jb, ':');
            jbuf_i64(&jb, lm->seats[s].sp_id);
        }
        JBUF_LIT(&jb, "},\"taken\":{");
        bool first_tk = true;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (lm->seats[s].sp_id < 0) continue;
            if (!first_tk) jbuf_char(&jb, ',');
            first_tk = false;
            jbuf_char(&jb, '"');
            jbuf_i64(&jb, lm->seats[s].sp_id);
            JBUF_LIT(&jb, "\":");
            jbuf_str(&jb, lm->player_ids[s]);
        }
        JBUF_LIT(&jb, "},\"untimed\":false,\"concurrent\":true}");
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
    JBUF_LIT(&jb, ",\"revivalUnavailableReason\":null,\"lp\":");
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
    JBUF_LIT(&jb, ",\"canReady\":");
    jbuf_bool(&jb, alive && lm->phase == SH_PHASE_PREP);
    JBUF_LIT(&jb, ",\"personalChoice\":null");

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
    JBUF_LIT(&jb, ",\"specialRefresh\":false,\"specialRefreshArmed\":false,\"layout\":{\"chess\":");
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
    JBUF_LIT(&jb, "],\"rewardOffer\":null}");

    /* hand (active first, padded to 8 with trailing nulls), temp (5), bench, board */
    JBUF_LIT(&jb, ",\"hand\":");
    emit_unit_array(&jb, lm, p->hand, SH_MATCH_HAND_SLOTS, false, 8);
    JBUF_LIT(&jb, ",\"temp\":");
    emit_unit_array(&jb, lm, p->bench, SH_MATCH_BENCH_SLOTS, false, 5);
    JBUF_LIT(&jb, ",\"bench\":");
    emit_unit_array(&jb, lm, p->bench, SH_MATCH_BENCH_SLOTS, false, 0);
    JBUF_LIT(&jb, ",\"board\":");
    emit_unit_array(&jb, lm, p->board, SH_MATCH_BOARD_SLOTS, true, 0);

    JBUF_LIT(&jb, ",\"boardOps\":[],\"prepMapChars\":[],\"deployCap\":");
    jbuf_i64(&jb, p->deploy_cap);
    JBUF_LIT(&jb, ",\"deployCount\":");
    jbuf_i64(&jb, deploy_cnt);
    JBUF_LIT(&jb, ",\"bonds\":");
    emit_bond_array(&jb, lm, p, true, false);
    JBUF_LIT(&jb, ",\"effects\":[");
    if (band_str) {
        JBUF_LIT(&jb, "{\"id\":");
        jbuf_str(&jb, band_str);
        JBUF_LIT(&jb, ",\"name\":");
        jbuf_str(&jb, band_str);
        JBUF_LIT(&jb, ",\"desc\":\"\",\"iconKind\":\"band\",\"iconId\":");
        jbuf_str(&jb, band_str);
        jbuf_char(&jb, '}');
    }
    JBUF_LIT(&jb, "],\"nextEnemies\":[],\"loadout\":{},\"skins\":{},\"ops\":{},\"standIns\":[],\"diy\":{},\"diyBanned\":[]");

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

    char fid[32];
    format_seat_field_id(fid, seat);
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
    JBUF_LIT(&jb, ",\"round\":");
    jbuf_i64(&jb, lm->round);
    JBUF_LIT(&jb, ",\"seed\":");
    jbuf_u64(&jb, b ? b->cfg.seed : lm->match_seed);
    JBUF_LIT(&jb, ",\"timeLimit\":");
    jbuf_f3(&jb, b ? b->cfg.time_limit : lm->cfg.battle_time_limit);
    JBUF_LIT(&jb, ",\"rect\":{\"r0\":0,\"r1\":");
    jbuf_i64(&jb, SH_ROWS - 1);
    JBUF_LIT(&jb, ",\"c0\":0,\"c1\":");
    jbuf_i64(&jb, SH_COLS - 1);
    JBUF_LIT(&jb, "},\"players\":[{\"playerId\":");
    jbuf_str(&jb, lm->player_ids[seat]);
    JBUF_LIT(&jb, ",\"seat\":");
    jbuf_i64(&jb, seat);
    JBUF_LIT(&jb, ",\"side\":\"L\",\"colOffset\":0,\"bandId\":");
    if (band_str) jbuf_str(&jb, band_str);
    else JBUF_LIT(&jb, "null");
    JBUF_LIT(&jb, ",\"board\":");
    emit_unit_array(&jb, lm, p->board, SH_MATCH_BOARD_SLOTS, true, 0);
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
    jbuf_i64(&jb, lm->combat_speed);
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
                       : (u->kind == SH_KIND_DEVICE) ? "art"
                                                     : "op";
    const char *side_s = (u->side == SH_SIDE_ENEMY) ? "enemy" : "ally";
    const char *dir_s  = (u->dir == SH_DIR_UP)    ? "UP"
                       : (u->dir == SH_DIR_DOWN)  ? "DOWN"
                       : (u->dir == SH_DIR_LEFT)  ? "LEFT"
                                                  : "RIGHT";
    int32_t facing = (u->dir == SH_DIR_LEFT) ? -1 : 1;
    const ShUnitDefEntry *def = (lm->gd && u->def_id >= 0) ? sh_gd_get_unit(lm->gd, u->def_id) : NULL;
    char id_tmp[32];
    const char *def_str = (def && def->id_str[0] != '\0') ? def->id_str : NULL;
    if (!def_str) {
        ShJsonBuf tmp;
        jbuf_init(&tmp, id_tmp, sizeof(id_tmp));
        JBUF_LIT(&tmp, u->side == SH_SIDE_ENEMY ? "enemy_" : "chess_");
        jbuf_i64(&tmp, u->def_id);
        jbuf_finish(&tmp);
        def_str = id_tmp;
    }
    int32_t tier = def ? (int32_t)def->tier : (u->is_boss ? 3 : 1);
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
    JBUF_LIT(jb, ",\"name\":");
    jbuf_str(jb, def_str);
    JBUF_LIT(jb, ",\"tier\":");
    jbuf_i64(jb, tier);
    JBUF_LIT(jb, ",\"golden\":false,\"atkInterval\":");
    jbuf_f3(jb, interval);
    JBUF_LIT(jb, ",\"spine\":");
    jbuf_str(jb, def_str);
    JBUF_LIT(jb, ",\"avatar\":");
    jbuf_str(jb, def_str);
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
    if (u->is_boss) {
        JBUF_LIT(jb, ",\"boss\":true");
    }
    if (u->hidden && u->alive && u->deployed) {
        JBUF_LIT(jb, ",\"hidden\":true");
    }
    (void)b;
    jbuf_char(jb, '}');
}

size_t sh_live_match_emit_field_json(const ShLiveMatch *lm, int32_t seat,
                                     char *buf, size_t cap) {
    if (!lm || !seat_valid(lm, seat)) return 0u;
    const ShBattle *b = lm->battles[seat];
    bool is_boss = (lm->boss_round > 0 && lm->round == lm->boss_round);
    const char *kind_str = is_boss ? "boss" : "normal";
    char fid[32];
    format_seat_field_id(fid, seat);

    ShJsonBuf jb;
    jbuf_init(&jb, buf, cap);

    JBUF_LIT(&jb, "{\"t\":\"m.field\",\"fieldId\":");
    jbuf_str(&jb, fid);
    JBUF_LIT(&jb, ",\"kind\":");
    jbuf_str(&jb, kind_str);
    JBUF_LIT(&jb, ",\"live\":true,\"rect\":{\"r0\":0,\"r1\":");
    jbuf_i64(&jb, SH_ROWS - 1);
    JBUF_LIT(&jb, ",\"c0\":0,\"c1\":");
    jbuf_i64(&jb, SH_COLS - 1);
    JBUF_LIT(&jb, "},\"stageId\":");
    jbuf_str(&jb, lm->stage_id);
    JBUF_LIT(&jb, ",\"players\":[");
    jbuf_str(&jb, lm->player_ids[seat]);
    JBUF_LIT(&jb, "],\"sides\":{");
    jbuf_str(&jb, lm->player_ids[seat]);
    JBUF_LIT(&jb, ":\"L\"},\"units\":[");

    if (b) {
        bool first = true;
        for (int32_t i = 0; i < b->unit_count; i++) {
            const ShUnit *u = &b->units[i];
            if (!u->alive && !u->deployed) continue;
            if (!first) jbuf_char(&jb, ',');
            first = false;
            emit_battle_unit_info_json(&jb, lm, b, seat, u);
        }
    }
    JBUF_LIT(&jb, "]}");
    return jbuf_finish(&jb);
}

size_t sh_live_match_emit_result_json(const ShLiveMatch *lm, char *buf, size_t cap) {
    if (!lm) return 0u;
    ShJsonBuf jb;
    jbuf_init(&jb, buf, cap);

    char mid_str[32];
    format_match_id_str(mid_str, lm->match.match_id);
    int64_t duration_ms = lm->last_tick_ms - lm->match_started_ms;
    if (duration_ms < 0) duration_ms = 0;

    JBUF_LIT(&jb, "{\"t\":\"m.result\",\"matchId\":");
    jbuf_str(&jb, mid_str);
    JBUF_LIT(&jb, ",\"victory\":");
    jbuf_bool(&jb, lm->victory);
    JBUF_LIT(&jb, ",\"roundsPassed\":");
    jbuf_i64(&jb, lm->rounds_passed);
    JBUF_LIT(&jb, ",\"lastRound\":");
    jbuf_i64(&jb, lm->max_rounds);
    JBUF_LIT(&jb, ",\"maxRounds\":");
    jbuf_i64(&jb, lm->max_rounds);
    JBUF_LIT(&jb, ",\"hiddenReached\":false,\"hiddenCleared\":false,\"reason\":");
    jbuf_str(&jb, lm->victory ? "victory" : "defeat");
    JBUF_LIT(&jb, ",\"teamLp\":");
    jbuf_i64(&jb, lm->team_lp);
    JBUF_LIT(&jb, ",\"sharedBossHp\":");
    jbuf_i64(&jb, lm_round_i64(lm->shared_boss_hp));
    JBUF_LIT(&jb, ",\"modeId\":");
    jbuf_str(&jb, lm->mode_id);
    JBUF_LIT(&jb, ",\"difficulty\":");
    jbuf_str(&jb, lm->difficulty);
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
            int32_t tier = (cat && u->chess_idx >= 0 && u->chess_idx < cat->num_chess)
                               ? (int32_t)cat->chess[u->chess_idx].tier
                               : 1;
            JBUF_LIT(&jb, "{\"id\":");
            jbuf_str(&jb, cid_str);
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
        JBUF_LIT(&jb, ",\"activatedLayers\":0,\"lpLost\":");
        jbuf_i64(&jb, ls->lp_lost);
        JBUF_LIT(&jb, ",\"perfectRounds\":");
        jbuf_i64(&jb, ls->perfect_rounds);
        JBUF_LIT(&jb, "},\"title\":null,\"trophies\":0,\"reward\":0,\"kills\":");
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
        JBUF_LIT(&jb, "[\"spawn\",");
        emit_battle_unit_info_json(&jb, lm, b, seat, u);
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

static void emit_battle_frames(ShLiveMatch *lm, int32_t seat, ShBattle *b,
                               bool emit_dmg, bool force_final,
                               ShMatchEmitFn emit_fn, void *emit_ctx) {
    if (!emit_fn || !b) return;
    if (!ensure_emit_buf(lm, SH_LIVE_EMIT_INIT_CAP)) return;

    ShLiveSeat *ls = &lm->seats[seat];
    char fid[32];
    format_seat_field_id(fid, seat);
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
            ls->last_sync_tick = b->tick_count;
            sh_wire_tracker_mark_sync(&lm->wire, b);
        }
    }

    if (emit_dmg || force_final) {
        const char *kind_str = (b->cfg.kind == SH_BATTLE_BOSS) ? "boss" : "normal";
        size_t len = sh_wire_emit_damage(b, fid, kind_str, lm->round, lm->gd,
                                         lm->emit_buf, lm->emit_buf_cap);
        if (len >= lm->emit_buf_cap) {
            if (ensure_emit_buf(lm, len + 1u)) {
                len = sh_wire_emit_damage(b, fid, kind_str, lm->round, lm->gd,
                                          lm->emit_buf, lm->emit_buf_cap);
            }
        }
        if (len < lm->emit_buf_cap) {
            emit_fn(emit_ctx, seat, "b.damage", lm->emit_buf, len);
        }
    }

    if (lm->events.count > 0u) {
        size_t len = sh_wire_emit_events(&lm->events, fid, b->time,
                                         lm->emit_buf, lm->emit_buf_cap);
        if (len >= lm->emit_buf_cap) {
            if (ensure_emit_buf(lm, len + 1u)) {
                len = sh_wire_emit_events(&lm->events, fid, b->time,
                                          lm->emit_buf, lm->emit_buf_cap);
            }
        }
        if (len > 0u && len < lm->emit_buf_cap) {
            emit_fn(emit_ctx, seat, "b.ev", lm->emit_buf, len);
        }
    }
}

/* =========================================================================
 * Combat Stepping & Round Settlement
 * ========================================================================= */

static void step_combat_phase(ShLiveMatch *lm, int64_t now_ms,
                              ShMatchEmitFn emit_fn, void *emit_ctx) {
    int64_t dt_ms = now_ms - lm->last_tick_ms;
    if (dt_ms < 0) dt_ms = 0;
    lm->last_tick_ms = now_ms;

    lm->combat_accum_ms += (double)dt_ms * (double)lm->combat_speed;
    const double tick_ms = 1000.0 * SH_TICK; /* 33.3333... ms */
    int32_t total_ticks = (int32_t)floor(lm->combat_accum_ms / tick_ms);
    if (total_ticks > 0) {
        lm->combat_accum_ms -= (double)total_ticks * tick_ms;
        if (lm->cfg.max_ticks_per_step > 0 && total_ticks > lm->cfg.max_ticks_per_step) {
            total_ticks = lm->cfg.max_ticks_per_step;
        }
    }

    bool is_boss = (lm->boss_round > 0 && lm->round == lm->boss_round);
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

        if (n_active > 0 && step_n > 0) {
            if (lm->battle_pool && n_active > 1) {
                sh_pool_step_batch(lm->battle_pool, active_battles, n_active, step_n);
            } else {
                for (int32_t i = 0; i < n_active; i++) {
                    sh_battle_advance(active_battles[i], step_n);
                }
            }
        }

        /* Synchronize shared boss HP across all active seats */
        if (is_boss && n_active > 0) {
            double total_delta = 0.0;
            for (int32_t i = 0; i < n_active; i++) {
                int32_t s = active_seats[i];
                ShBattle *b = active_battles[i];
                double dealt = lm->seats[s].prev_boss_hp - b->shared_boss_hp;
                if (dealt > 0.0) {
                    total_delta += dealt;
                    lm->seats[s].total_boss_dmg += dealt;
                }
            }
            if (total_delta > 0.0) {
                lm->shared_boss_hp -= total_delta;
                if (lm->shared_boss_hp < 0.0) lm->shared_boss_hp = 0.0;
                lm->dirty_public = true;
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
        }

        bool emit_dmg = sh_wire_tracker_poll_damage(&lm->wire, now_ms);
        bool all_done = true;

        for (int32_t s = 0; s < lm->match.num_players; s++) {
            ShBattle *b = lm->battles[s];
            ShLiveSeat *ls = &lm->seats[s];
            if (!b) continue;

            /* Record kill/leak combat events into ring */
            if (b->killed > ls->prev_killed) {
                int32_t dk = b->killed - ls->prev_killed;
                for (int32_t k = 0; k < dk && k < 16; k++) {
                    sh_ev_push_die(&lm->events, 1000 + ls->prev_killed + k, 1);
                }
                ls->prev_killed = b->killed;
            }
            if (b->leaked_count > ls->prev_leaked) {
                int32_t dl = b->leaked_count - ls->prev_leaked;
                for (int32_t k = 0; k < dl && k < 16; k++) {
                    sh_ev_push_leak(&lm->events, 2000 + ls->prev_leaked + k, 1);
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
        enter_phase(lm, SH_PHASE_SETTLE, now_ms);
    }
}

static void execute_round_start(ShLiveMatch *lm, int64_t now_ms) {
    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        ShMatchPlayer *p = &lm->match.players[s];
        if (lm->round > 1) {
            p->gold += sh_match_calc_round_income(&lm->match, s);
        }
        p->ready = 0;
        sh_match_shop_refresh(&lm->match, s, p->shop_frozen != 0, true);
        sh_match_recalc_bonds(&lm->match, s);
    }
    enter_phase(lm, SH_PHASE_PREP, now_ms);
}

static void execute_settle(ShLiveMatch *lm, int64_t now_ms) {
    int32_t total_round_leaks = 0;

    for (int32_t s = 0; s < lm->match.num_players; s++) {
        if (!seat_alive(lm, s)) continue;
        ShMatchPlayer *p = &lm->match.players[s];
        ShLiveSeat *ls = &lm->seats[s];
        ShBattle *b = lm->battles[s];

        int32_t leaks = 0;
        int32_t killed = 0;
        if (b) {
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

        ls->total_kills += killed;
        ls->total_leaks += leaks;
        total_round_leaks += leaks;

        if (leaks > 0) {
            p->hp -= leaks;
            if (p->hp < 0) p->hp = 0;
            ls->lp_lost += leaks;
            p->win_streak = 0;
            p->lose_streak++;
            ls->rounds_lost++;
            if (p->hp <= 0) {
                p->eliminated = 1;
                if (ls->eliminated_round == 0) ls->eliminated_round = lm->round;
            }
        } else {
            p->lose_streak = 0;
            p->win_streak++;
            ls->rounds_won++;
            ls->perfect_rounds++;
        }
    }

    if (total_round_leaks > 0) {
        lm->team_lp -= total_round_leaks;
        if (lm->team_lp < 0) lm->team_lp = 0;
    }

    int32_t alive = count_alive_seats(lm);
    bool defeated = (lm->team_lp <= 0) || (alive == 0);
    if (!defeated) {
        lm->rounds_passed = lm->round;
    }

    if (defeated) {
        lm->victory = false;
        enter_phase(lm, SH_PHASE_RESULT, now_ms);
    } else if (lm->round >= lm->max_rounds) {
        lm->victory = true;
        enter_phase(lm, SH_PHASE_RESULT, now_ms);
    } else {
        lm->round++;
        lm->match.round = lm->round;
        enter_phase(lm, SH_PHASE_ROUND_START, now_ms);
    }
}

/* =========================================================================
 * Main Match Ticker (sh_live_match_tick)
 * ========================================================================= */

void sh_live_match_tick(ShLiveMatch *lm, int64_t now_ms,
                        ShMatchEmitFn emit_fn, void *emit_ctx) {
    if (!lm) return;

    switch (lm->phase) {
        case SH_PHASE_INFO_CHECK:
            sh_live_match_run_bots(lm, now_ms);
            if (all_alive_seats_ready(lm) || now_ms >= lm->phase_deadline_ms) {
                enter_phase(lm, SH_PHASE_BAND_DRAFT, now_ms);
            }
            break;

        case SH_PHASE_BAND_DRAFT:
            sh_live_match_run_bots(lm, now_ms);
            if (now_ms >= lm->phase_deadline_ms) {
                /* Auto-pick band on deadline for any unpicked alive seat */
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    if (seat_alive(lm, s) && lm->seats[s].band_id < 0) {
                        lm->seats[s].band_id = sh_rng_int(&lm->match.rng_misc, lm->cfg.num_bands);
                        lm->match.players[s].ready = 1;
                    }
                }
            }
            if (all_alive_seats_picked_band(lm)) {
                enter_phase(lm, SH_PHASE_SP_DRAFT, now_ms);
            }
            break;

        case SH_PHASE_SP_DRAFT:
            sh_live_match_run_bots(lm, now_ms);
            if (now_ms >= lm->phase_deadline_ms) {
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    if (seat_alive(lm, s) && lm->seats[s].sp_id < 0) {
                        lm->seats[s].sp_id = sh_rng_int(&lm->match.rng_misc, lm->cfg.num_sps);
                        lm->match.players[s].ready = 1;
                    }
                }
            }
            if (all_alive_seats_picked_sp(lm)) {
                enter_phase(lm, SH_PHASE_ROUND_START, now_ms);
            }
            break;

        case SH_PHASE_ROUND_START:
            execute_round_start(lm, now_ms);
            break;

        case SH_PHASE_PREP:
            sh_live_match_run_bots(lm, now_ms);
            if (all_alive_seats_ready(lm) || now_ms >= lm->phase_deadline_ms) {
                start_combat_phase(lm, now_ms);
            }
            break;

        case SH_PHASE_COMBAT:
            if (lm->b_start_pending) {
                lm->b_start_pending = false;
                if (lm->dirty_public) {
                    emit_public_frame(lm, now_ms, emit_fn, emit_ctx);
                    lm->dirty_public = false;
                }
                for (int32_t s = 0; s < lm->match.num_players; s++) {
                    if (lm->battles[s]) {
                        emit_b_start_frame(lm, s, now_ms, emit_fn, emit_ctx);
                        emit_field_frame(lm, s, emit_fn, emit_ctx);
                    }
                }
            }
            step_combat_phase(lm, now_ms, emit_fn, emit_ctx);
            break;

        case SH_PHASE_SETTLE:
            execute_settle(lm, now_ms);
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
    if (lm->dirty_public) {
        emit_public_frame(lm, now_ms, emit_fn, emit_ctx);
        lm->dirty_public = false;
    }
    if (lm->phase == SH_PHASE_COMBAT && lm->b_start_pending) {
        lm->b_start_pending = false;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (lm->battles[s]) {
                emit_b_start_frame(lm, s, now_ms, emit_fn, emit_ctx);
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
} ShLiveCheckpointMeta;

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
} ShLiveSeatPacked;

size_t sh_live_match_checkpoint_size(const ShLiveMatch *lm) {
    if (!lm) return 0u;
    size_t match_sz = sh_match_checkpoint_size(&lm->match);
    size_t np = (lm->match.num_players >= 0 && lm->match.num_players <= SH_MAX_PLAYER_CAPACITY)
                    ? (size_t)lm->match.num_players : 0u;
    return sizeof(ShLiveCheckpointHeader)
         + sizeof(ShLiveCheckpointMeta)
         + np * sizeof(ShLiveSeatPacked)
         + match_sz;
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
        memcpy(p, &sp, sizeof(sp));
        p += sizeof(sp);
    }

    size_t match_blob_cap = (size_t)((buf + buf_cap) - p);
    size_t match_blob_len = 0u;
    ShMatchErr merr = sh_match_checkpoint_save(&lm->match, p, match_blob_cap, &match_blob_len);
    if (merr != SH_MATCH_OK) return map_match_err(merr);
    p += match_blob_len;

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
    if ((size_t)hdr.payload_bytes != min_payload ||
        buf_len < sizeof(ShLiveCheckpointHeader) + min_payload) {
        return SH_LIVE_ERR_CORRUPT;
    }

    const uint8_t *payload = buf + sizeof(ShLiveCheckpointHeader);
    uint32_t actual_crc = sh_match_crc32(payload, min_payload);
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
    }

    ShMatchErr merr = sh_match_checkpoint_load(&lm->match, resources_cfg->catalog,
                                               p, (size_t)hdr.match_blob_bytes);
    if (merr != SH_MATCH_OK) {
        sh_live_match_deinit(lm);
        return map_match_err(merr);
    }

    sh_wire_tracker_init(&lm->wire, (double)lm->combat_speed, lm->cfg.snap_hz, lm->last_tick_ms);
    lm->dirty_public = true;
    mark_dirty_all_priv(lm);
    return SH_LIVE_OK;
}
