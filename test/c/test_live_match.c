/* test/c/test_live_match.c — Pure C23 tests & 100-match benchmark for sh_live_match */

#define _POSIX_C_SOURCE 200809L

#include "stronghold/sh_live_match.h"
#include "stronghold/sh_match_rules.h"
#include "stronghold/sh_kits_shared.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_pass = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
    g_pass++; \
} while (0)

/* =========================================================================
 * Strict RFC 8259 Recursive-Descent JSON Validator
 * ========================================================================= */

typedef struct JsonCursor {
    const char *p;
} JsonCursor;

static void json_ws(JsonCursor *c) {
    while (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n') c->p++;
}

static bool json_parse_value(JsonCursor *c, int depth);

static bool json_parse_string(JsonCursor *c) {
    if (*c->p != '"') return false;
    c->p++;
    while (*c->p && *c->p != '"') {
        unsigned char ch = (unsigned char)*c->p;
        if (ch < 0x20u) return false;
        if (ch == '\\') {
            c->p++;
            char esc = *c->p;
            if (esc == '"' || esc == '\\' || esc == '/' || esc == 'b' ||
                esc == 'f' || esc == 'n' || esc == 'r' || esc == 't') {
                c->p++;
            } else if (esc == 'u') {
                c->p++;
                for (int i = 0; i < 4; i++) {
                    char h = *c->p++;
                    bool hex = (h >= '0' && h <= '9') ||
                               (h >= 'a' && h <= 'f') ||
                               (h >= 'A' && h <= 'F');
                    if (!hex) return false;
                }
            } else {
                return false;
            }
        } else {
            c->p++;
        }
    }
    if (*c->p != '"') return false;
    c->p++;
    return true;
}

static bool json_parse_number(JsonCursor *c) {
    if (*c->p == '-') c->p++;
    if (*c->p == '0') {
        c->p++;
    } else if (*c->p >= '1' && *c->p <= '9') {
        while (*c->p >= '0' && *c->p <= '9') c->p++;
    } else {
        return false;
    }
    if (*c->p == '.') {
        c->p++;
        if (!(*c->p >= '0' && *c->p <= '9')) return false;
        while (*c->p >= '0' && *c->p <= '9') c->p++;
    }
    if (*c->p == 'e' || *c->p == 'E') {
        c->p++;
        if (*c->p == '+' || *c->p == '-') c->p++;
        if (!(*c->p >= '0' && *c->p <= '9')) return false;
        while (*c->p >= '0' && *c->p <= '9') c->p++;
    }
    return true;
}

static bool json_parse_array(JsonCursor *c, int depth) {
    if (*c->p != '[') return false;
    c->p++;
    json_ws(c);
    if (*c->p == ']') { c->p++; return true; }
    for (;;) {
        if (!json_parse_value(c, depth + 1)) return false;
        json_ws(c);
        if (*c->p == ',') { c->p++; json_ws(c); continue; }
        if (*c->p == ']') { c->p++; return true; }
        return false;
    }
}

static bool json_parse_object(JsonCursor *c, int depth) {
    if (*c->p != '{') return false;
    c->p++;
    json_ws(c);
    if (*c->p == '}') { c->p++; return true; }
    for (;;) {
        if (!json_parse_string(c)) return false;
        json_ws(c);
        if (*c->p != ':') return false;
        c->p++;
        if (!json_parse_value(c, depth + 1)) return false;
        json_ws(c);
        if (*c->p == ',') { c->p++; json_ws(c); continue; }
        if (*c->p == '}') { c->p++; return true; }
        return false;
    }
}

static bool json_parse_value(JsonCursor *c, int depth) {
    if (depth > 32) return false;
    json_ws(c);
    char ch = *c->p;
    if (ch == '{') return json_parse_object(c, depth);
    if (ch == '[') return json_parse_array(c, depth);
    if (ch == '"') return json_parse_string(c);
    if (ch == '-' || (ch >= '0' && ch <= '9')) return json_parse_number(c);
    if (strncmp(c->p, "true", 4) == 0) { c->p += 4; return true; }
    if (strncmp(c->p, "false", 5) == 0) { c->p += 5; return true; }
    if (strncmp(c->p, "null", 4) == 0) { c->p += 4; return true; }
    return false;
}

static bool json_is_valid(const char *s, size_t len) {
    if (!s || len == 0u || s[len] != '\0') return false;
    JsonCursor c = { s };
    if (!json_parse_value(&c, 0)) return false;
    json_ws(&c);
    return (size_t)(c.p - s) == len && *c.p == '\0';
}

/* =========================================================================
 * Shared Test Fixture: Catalog, ItemPool, GameData, Prewarmed Grid
 * ========================================================================= */

typedef struct TestFixture {
    ShMatchCatalog   cat;
    ShSharedItemPool item_pool;
    ShGameData      *gd;
    int32_t          chess_def_ids[SH_MAX_CHESS_DEFS];
    ShGrid           grid;
} TestFixture;

static const char *const TEST_STAGE_ROWS[SH_ROWS] = {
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

static void fixture_init(TestFixture *f) {
    memset(f, 0, sizeof(*f));
    sh_match_catalog_default(&f->cat);

    /* 4 bonds */
    f->cat.num_bonds = 4;
    for (int32_t b = 0; b < 4; b++) {
        f->cat.bonds[b].is_core = (b < 2) ? 1 : 0;
        f->cat.bonds[b].weight = 1;
        f->cat.bonds[b].count_mode = SH_BOND_MODE_BOARD;
        f->cat.bonds[b].threshold_cnt = 2;
        f->cat.bonds[b].thresholds[0] = 2;
        f->cat.bonds[b].thresholds[1] = 4;
    }

    /* 12 chess units across tiers 1..4 (mix of melee blockers & ranged casters/snipers) */
    f->cat.num_chess = 12;
    f->gd = sh_gd_create(32);
    CHECK(f->gd != NULL);

    static const int32_t melee_rng[4] = { 0, 0, 0, 1 };
    static const int32_t ranged_rng[16] = {
        0, 0, 0, 1, 0, 2, 0, 3, -1, 1, 1, 1, -1, 2, 1, 2
    };

    for (int32_t i = 0; i < 12; i++) {
        uint8_t tier = (uint8_t)(1 + (i / 3)); /* 3 per tier: 1,2,3,4 */
        bool ranged = (i % 3 == 2);
        ShChessDef *cd = &f->cat.chess[i];
        cd->tier = tier;
        cd->price = tier;
        cd->sell_price = tier;
        cd->elite_sell = (uint8_t)(tier * 2 + 1);
        cd->pool_copies = (uint8_t)(18 - tier * 2);
        cd->merge_count = 3;
        cd->position = ranged ? 1 : 0;
        cd->bond_count = 2;
        cd->bonds[0] = (uint8_t)(i % 4);
        cd->bonds[1] = (uint8_t)((i + 1) % 4);

        ShUnitDefEntry e;
        memset(&e, 0, sizeof(e));
        e.def_id = 100 + i;
        snprintf(e.id_str, sizeof(e.id_str), "%s_%02d", ranged ? "op_ranged" : "op_melee", i);
        e.base.max_hp = ranged ? (1400.0 + 300.0 * tier) : (2600.0 + 500.0 * tier);
        e.base.atk = ranged ? (420.0 + 110.0 * tier) : (350.0 + 95.0 * tier);
        e.base.def = ranged ? (110.0 + 25.0 * tier) : (320.0 + 75.0 * tier);
        e.base.res = ranged ? 15.0 : 10.0;
        e.base.aspd = 100.0;
        e.base.bat = ranged ? 1.15 : 1.0;
        e.base.block_cnt = ranged ? 1.0 : (tier >= 3 ? 3.0 : 2.0);
        e.base.sp_recovery = 1.0;
        e.base.cost = 10.0 + 2.0 * tier;
        e.base.respawn_time = 15.0;

        e.profile.dmg_type = ranged ? SH_DMG_ARTS : SH_DMG_PHYS;
        e.profile.ranged = ranged;
        e.profile.can_hit_fly = ranged;
        e.profile.max_targets = ranged ? 2 : 1;
        e.profile.multi_hit = 1;
        e.profile.dmg_mul = 1.0;
        e.profile.splash_mul = 1.0;
        e.profile.elem_id = ranged ? SH_ELEM_BURN : -1;
        e.profile.elem_ratio = ranged ? 0.35 : 0.0;

        e.skill.enabled = true;
        e.skill.auto_cast = true;
        e.skill.sp_type = 0;
        e.skill.sp_cost = 10.0;
        e.skill.init_sp = 6.0;
        e.skill.duration = 5.0;
        e.skill.atk_pct_bonus = 0.5;
        e.skill.dmg_type_override = -1;

        if (ranged) {
            memcpy(e.rel_range_rc, ranged_rng, sizeof(ranged_rng));
            e.rel_range_count = 8;
        } else {
            memcpy(e.rel_range_rc, melee_rng, sizeof(melee_rng));
            e.rel_range_count = 2;
        }
        e.tier = tier;
        e.pool_copies = cd->pool_copies;
        e.bond_ids[0] = cd->bonds[0];
        e.bond_ids[1] = cd->bonds[1];
        e.bond_count = 2;

        CHECK(sh_gd_register_unit(f->gd, &e) == 100 + i);
        f->chess_def_ids[i] = 100 + i;
    }

    /* 6 items across tiers 1..3 */
    int32_t item_caps[6] = { 6, 6, 6, 6, 4, 4 };
    uint8_t item_tiers[6] = { 1, 1, 2, 2, 3, 3 };
    int16_t item_bonds[6] = { 0, 1, 2, 3, -1, -1 };
    CHECK(sh_item_pool_init(&f->item_pool, 6, item_caps, item_tiers,
                            NULL, NULL, item_bonds, NULL, 1.0));
    for (int32_t i = 0; i < 6; i++) f->cat.item_prices[i] = 2;

    ShRect rect = { 0, SH_ROWS - 1, 0, SH_COLS - 1 };
    sh_grid_init(&f->grid, rect);
    sh_grid_load_default_rows(&f->grid, TEST_STAGE_ROWS, SH_ROWS);
    sh_grid_prewarm(&f->grid);
}

static void fixture_destroy(TestFixture *f) {
    sh_gd_destroy(f->gd);
    sh_grid_free(&f->grid);
}

/* =========================================================================
 * Emit Capture Collector (strictly validates EVERY emitted JSON frame)
 * ========================================================================= */

typedef struct EmitStats {
    int32_t count_public;
    int32_t count_private;
    int32_t count_result;
    int32_t count_b_start;
    int32_t count_snap;
    int32_t count_sync;
    int32_t count_damage;
    int32_t count_ev;
    int32_t count_ext;
    int32_t count_invalid_json;
    char    last_result[16384];
} EmitStats;

static void capture_emit(void *ctx, int32_t target, const char *msg_type,
                         const char *json_ptr, size_t json_len) {
    (void)target;
    EmitStats *st = (EmitStats *)ctx;
    if (!json_is_valid(json_ptr, json_len)) {
        st->count_invalid_json++;
        fprintf(stderr, "[INVALID JSON] type=%s len=%zu payload=%.200s\n",
                msg_type, json_len, json_ptr ? json_ptr : "");
    }
    if (strcmp(msg_type, "m.public") == 0)       st->count_public++;
    else if (strcmp(msg_type, "m.private") == 0) st->count_private++;
    else if (strcmp(msg_type, "b.start") == 0)   st->count_b_start++;
    else if (strcmp(msg_type, "m.result") == 0) {
        st->count_result++;
        size_t cp = json_len < sizeof(st->last_result) - 1u ? json_len : sizeof(st->last_result) - 1u;
        memcpy(st->last_result, json_ptr, cp);
        st->last_result[cp] = '\0';
    }
    else if (strcmp(msg_type, "b.snap") == 0)    st->count_snap++;
    else if (strcmp(msg_type, "b.sync") == 0)    st->count_sync++;
    else if (strcmp(msg_type, "m.damage") == 0 || strcmp(msg_type, "b.damage") == 0)  st->count_damage++;
    else if (strcmp(msg_type, "b.ev") == 0)      st->count_ev++;
    else if (strcmp(msg_type, "b.ext") == 0)     st->count_ext++;
}

static ShLiveErr send_json(ShLiveMatch *lm, int32_t seat, const char *js, int64_t now_ms) {
    return sh_live_match_handle_json(lm, seat, js, strlen(js), now_ms);
}

/* =========================================================================
 * Test 1: Raw JSON g.* Command Parser & All 16 Command Handlers
 * ========================================================================= */

static void test_commands_and_json_routing(const TestFixture *f) {
    ShLiveMatchConfig cfg;
    sh_live_match_config_default(&cfg);
    cfg.match_id = 101u;
    cfg.seed = 42u;
    cfg.num_players = 2;
    uint32_t pids[2] = { 1001u, 1002u };
    uint8_t bots[2] = { 0u, 1u };
    cfg.player_ids = pids;
    cfg.is_bot_flags = bots;
    cfg.catalog = &f->cat;
    cfg.init_item_pool = &f->item_pool;
    cfg.gd = f->gd;
    cfg.chess_def_ids = f->chess_def_ids;
    cfg.shared_grid = &f->grid;
    cfg.max_rounds = 3;
    cfg.boss_round = 3;
    cfg.start_ms = 1000;

    ShLiveMatch *lm = sh_live_match_create(&cfg);
    CHECK(lm != NULL);
    CHECK(lm->phase == SH_PHASE_INFO_CHECK);

    /* Reject malformed JSON & unknown command */
    CHECK(send_json(lm, 0, "{bad json", 1000) == SH_LIVE_ERR_BAD_JSON);
    CHECK(send_json(lm, 0, "{\"t\":\"g.nonexistent\"}", 1000) == SH_LIVE_ERR_BAD_CMD);
    CHECK(send_json(lm, 0, "{\"t\":\"g.shopBuy\",\"slot\":0}", 1000) == SH_LIVE_ERR_WRONG_PHASE);

    /* INFO_CHECK -> ready transitions immediately to BAND_DRAFT */
    CHECK(send_json(lm, 0, "{\"t\":\"g.ready\"}", 1050) == SH_LIVE_OK);
    CHECK(lm->phase == SH_PHASE_BAND_DRAFT);

    /* Pick choice + Pick band -> auto-picks bot band & transitions to SP_DRAFT */
    CHECK(send_json(lm, 0, "{\"t\":\"g.pickChoice\",\"choice\":1}", 1100) == SH_LIVE_OK);
    CHECK(lm->seats[0].choice_id == 1);
    CHECK(send_json(lm, 0, "{\"t\":\"g.pickBand\",\"band\":2}", 1150) == SH_LIVE_OK);
    CHECK(lm->seats[0].band_id == 2);
    CHECK(lm->seats[1].band_id >= 0);
    CHECK(lm->phase == SH_PHASE_SP_DRAFT);

    /* Pick SP -> auto-picks bot SP & transitions to ROUND_START */
    CHECK(send_json(lm, 0, "{\"t\":\"g.pickSp\",\"sp\":3}", 1200) == SH_LIVE_OK);
    CHECK(lm->seats[0].sp_id == 3);
    CHECK(lm->seats[1].sp_id >= 0);
    CHECK(lm->phase == SH_PHASE_ROUND_START);

    /* One tick runs ROUND_START -> PREP */
    EmitStats es = {0};
    sh_live_match_tick(lm, 1250, capture_emit, &es);
    CHECK(lm->phase == SH_PHASE_PREP);
    CHECK(es.count_invalid_json == 0);

    /* Give seat 0 extra gold so we can exercise every economy command */
    lm->match.players[0].gold = 40;

    /* SH_CMD_BUY_XP */
    int32_t lvl_before = lm->match.players[0].level;
    CHECK(send_json(lm, 0, "{\"t\":\"g.buyXp\"}", 1300) == SH_LIVE_OK);
    CHECK(lm->match.players[0].level > lvl_before);

    /* SH_CMD_SHOP_LOCK + manual SH_CMD_SHOP_REFRESH unfreezes shop & rolls fresh cards (official economy.js:299-302) */
    CHECK(send_json(lm, 0, "{\"t\":\"g.shopLock\",\"slot\":0,\"locked\":true}", 1310) == SH_LIVE_OK);
    CHECK(lm->match.players[0].shop[0].locked == 1);
    CHECK(send_json(lm, 0, "{\"t\":\"g.shopRefresh\"}", 1320) == SH_LIVE_OK);
    CHECK(lm->match.players[0].shop[0].locked == 0);
    CHECK(lm->match.players[0].shop_frozen == 0);

    /* Explicit unlock still succeeds cleanly */
    CHECK(send_json(lm, 0, "{\"t\":\"g.shopLock\",\"locked\":false}", 1330) == SH_LIVE_OK);
    CHECK(lm->match.players[0].shop[0].locked == 0);

    /* Force 3 identical chess in shop slots 0..2 to verify automatic 3-of-a-kind star-up */
    for (int32_t sl = 0; sl < 3; sl++) {
        lm->match.players[0].shop[sl].kind = SH_SLOT_CHESS;
        lm->match.players[0].shop[sl].chess_idx = 0;
        lm->match.players[0].shop[sl].price = 1;
        lm->match.players[0].shop[sl].bought = 0;
    }
    CHECK(send_json(lm, 0, "{\"t\":\"g.shopBuy\",\"slot\":0}", 1340) == SH_LIVE_OK);
    CHECK(send_json(lm, 0, "{\"t\":\"g.shopBuy\",\"slot\":1}", 1341) == SH_LIVE_OK);
    CHECK(send_json(lm, 0, "{\"t\":\"g.shopBuy\",\"slot\":2}", 1342) == SH_LIVE_OK);

    /* Verify star-2 merged unit exists in hand */
    uint32_t star2_uid = 0;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (lm->match.players[0].hand[i].active &&
            lm->match.players[0].hand[i].chess_idx == 0 &&
            lm->match.players[0].hand[i].star == 2) {
            star2_uid = lm->match.players[0].hand[i].uid;
            break;
        }
    }
    CHECK(star2_uid != 0);

    /* SH_CMD_PLACE_UNIT -> SH_CMD_MOVE_UNIT -> SH_CMD_RECALL_UNIT -> SH_CMD_PLACE_UNIT */
    char cmd_buf[256];
    snprintf(cmd_buf, sizeof(cmd_buf),
             "{\"t\":\"g.placeUnit\",\"uid\":%u,\"r\":9,\"c\":6,\"dir\":\"RIGHT\"}", star2_uid);
    CHECK(send_json(lm, 0, cmd_buf, 1350) == SH_LIVE_OK);

    snprintf(cmd_buf, sizeof(cmd_buf),
             "{\"t\":\"g.moveUnit\",\"uid\":%u,\"r\":10,\"c\":5,\"dir\":\"UP\"}", star2_uid);
    CHECK(send_json(lm, 0, cmd_buf, 1360) == SH_LIVE_OK);

    /* Verify moved position & dir */
    bool found_moved = false;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (lm->match.players[0].board[i].active &&
            lm->match.players[0].board[i].uid == star2_uid) {
            CHECK(lm->match.players[0].board[i].r == 10);
            CHECK(lm->match.players[0].board[i].c == 5);
            CHECK(lm->match.players[0].board[i].dir == SH_DIR_UP);
            found_moved = true;
        }
    }
    CHECK(found_moved);

    /* Recall back to hand, then place again */
    snprintf(cmd_buf, sizeof(cmd_buf), "{\"t\":\"g.recallUnit\",\"uid\":%u}", star2_uid);
    CHECK(send_json(lm, 0, cmd_buf, 1370) == SH_LIVE_OK);
    snprintf(cmd_buf, sizeof(cmd_buf),
             "{\"t\":\"g.placeUnit\",\"uid\":%u,\"r\":9,\"c\":6,\"dir\":1}", star2_uid);
    CHECK(send_json(lm, 0, cmd_buf, 1380) == SH_LIVE_OK);

    /* Buy an item and equip it onto star2_uid via SH_CMD_EQUIP_ITEM */
    int32_t item_slot = lm->match.players[0].shop_chess_slots;
    lm->match.players[0].shop[item_slot].kind = SH_SLOT_ITEM;
    lm->match.players[0].shop[item_slot].chess_idx = 0;
    lm->match.players[0].shop[item_slot].price = 2;
    lm->match.players[0].shop[item_slot].bought = 0;
    snprintf(cmd_buf, sizeof(cmd_buf), "{\"t\":\"g.shopBuy\",\"slot\":%d}", item_slot);
    CHECK(send_json(lm, 0, cmd_buf, 1390) == SH_LIVE_OK);

    uint32_t item_uid = 0;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (lm->match.players[0].hand[i].active &&
            lm->match.players[0].hand[i].kind == SH_PIECE_ITEM) {
            item_uid = lm->match.players[0].hand[i].uid;
            break;
        }
    }
    CHECK(item_uid != 0);

    snprintf(cmd_buf, sizeof(cmd_buf),
             "{\"t\":\"g.equipItem\",\"uid\":%u,\"targetUid\":%u}", item_uid, star2_uid);
    CHECK(send_json(lm, 0, cmd_buf, 1400) == SH_LIVE_OK);

    /* Buy a throwaway chess and sell it via SH_CMD_SELL */
    lm->match.players[0].shop[0].kind = SH_SLOT_CHESS;
    lm->match.players[0].shop[0].chess_idx = 1;
    lm->match.players[0].shop[0].price = 1;
    lm->match.players[0].shop[0].bought = 0;
    CHECK(send_json(lm, 0, "{\"t\":\"g.shopBuy\",\"slot\":0}", 1410) == SH_LIVE_OK);
    uint32_t sell_uid = 0;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (lm->match.players[0].hand[i].active &&
            lm->match.players[0].hand[i].chess_idx == 1) {
            sell_uid = lm->match.players[0].hand[i].uid;
            break;
        }
    }
    CHECK(sell_uid != 0);
    int32_t gold_pre_sell = lm->match.players[0].gold;
    snprintf(cmd_buf, sizeof(cmd_buf), "{\"t\":\"g.sell\",\"uid\":%u}", sell_uid);
    CHECK(send_json(lm, 0, cmd_buf, 1420) == SH_LIVE_OK);
    CHECK(lm->match.players[0].gold > gold_pre_sell);

    /* SH_CMD_SET_SPEED + SH_CMD_WATCH */
    CHECK(send_json(lm, 0, "{\"t\":\"g.setSpeed\",\"speed\":2}", 1430) == SH_LIVE_OK);
    CHECK(lm->combat_speed == 2);
    CHECK(send_json(lm, 0, "{\"t\":\"g.setSpeed\",\"speed\":3}", 1431) == SH_LIVE_ERR_INVALID_ARG);
    CHECK(send_json(lm, 0, "{\"t\":\"g.watch\",\"targetSeat\":1}", 1435) == SH_LIVE_OK);
    CHECK(lm->seats[0].watch_seat == 1);

    /* SH_CMD_READY in PREP -> transitions PREP -> COMBAT immediately! */
    CHECK(send_json(lm, 0, "{\"t\":\"g.ready\"}", 1450) == SH_LIVE_OK);
    CHECK(lm->phase == SH_PHASE_COMBAT);
    CHECK(lm->battles[0] != NULL && lm->battles[1] != NULL);

    /* SH_CMD_LEAVE on seat 0 leaves seat 1 alive */
    CHECK(send_json(lm, 0, "{\"t\":\"g.leave\"}", 1500) == SH_LIVE_OK);
    CHECK(lm->seats[0].left == true);
    CHECK(lm->match.players[0].eliminated == 1);

    sh_live_match_destroy(lm);
}

/* =========================================================================
 * Helper: Human scripted prep actions via raw JSON g.* commands
 * ========================================================================= */

static void human_play_prep_via_json(ShLiveMatch *lm, int32_t seat, int64_t now_ms) {
    ShMatchPlayer *p = &lm->match.players[seat];
    /* Buy all affordable chess slots */
    for (int32_t sl = 0; sl < p->shop_chess_slots; sl++) {
        if (p->shop[sl].kind == SH_SLOT_CHESS && !p->shop[sl].bought && p->gold >= p->shop[sl].price) {
            char buf[128];
            snprintf(buf, sizeof(buf), "{\"t\":\"g.shopBuy\",\"slot\":%d}", sl);
            send_json(lm, seat, buf, now_ms);
        }
    }
    /* Place hand units on open tiles */
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (!p->hand[i].active || p->hand[i].kind != SH_PIECE_CHESS) continue;
        uint32_t uid = p->hand[i].uid;
        bool placed = false;
        for (int32_t c = 7; c >= 3 && !placed; c--) {
            for (int32_t r = SH_BOARD_R0; r <= SH_BOARD_R1 && !placed; r++) {
                bool occ = false;
                for (int32_t bi = 0; bi < SH_MATCH_BOARD_SLOTS; bi++) {
                    if (p->board[bi].active && p->board[bi].r == r && p->board[bi].c == c) {
                        occ = true;
                        break;
                    }
                }
                if (!occ) {
                    char buf[128];
                    snprintf(buf, sizeof(buf),
                             "{\"t\":\"g.placeUnit\",\"uid\":%u,\"r\":%d,\"c\":%d,\"dir\":1}",
                             uid, r, c);
                    if (send_json(lm, seat, buf, now_ms) == SH_LIVE_OK) placed = true;
                }
            }
        }
    }
    /* Ready up -> triggers immediate PREP -> COMBAT when all humans ready */
    send_json(lm, seat, "{\"t\":\"g.ready\"}", now_ms);
}

/* =========================================================================
 * Test 2: Full Multi-Round Solo Match (INFO_CHECK -> ... -> BOSS -> ENDED)
 * ========================================================================= */

static void test_full_solo_match(const TestFixture *f) {
    ShLiveMatchConfig cfg;
    sh_live_match_config_default(&cfg);
    cfg.match_id = 201u;
    cfg.seed = 2026u;
    cfg.num_players = 1;
    uint32_t pids[1] = { 5001u };
    uint8_t bots[1] = { 0u };
    cfg.player_ids = pids;
    cfg.is_bot_flags = bots;
    cfg.catalog = &f->cat;
    cfg.init_item_pool = &f->item_pool;
    cfg.gd = f->gd;
    cfg.chess_def_ids = f->chess_def_ids;
    cfg.shared_grid = &f->grid;
    cfg.max_rounds = 4;
    cfg.boss_round = 4;
    cfg.team_lp = 50;
    cfg.shared_boss_hp = 5000.0;
    cfg.result_ms = 500;
    cfg.start_ms = 10000;

    ShLiveMatch *lm = sh_live_match_create(&cfg);
    CHECK(lm != NULL);

    EmitStats es = {0};
    uint32_t phases_seen = 0u;
    int64_t now = cfg.start_ms;
    bool boss_combat_seen = false;

    for (int32_t iter = 0; iter < 5000 && lm->phase != SH_PHASE_ENDED; iter++) {
        phases_seen |= (UINT32_C(1) << (uint32_t)lm->phase);

        if (lm->phase == SH_PHASE_INFO_CHECK) {
            CHECK(send_json(lm, 0, "{\"t\":\"g.ready\"}", now) == SH_LIVE_OK);
        } else if (lm->phase == SH_PHASE_BAND_DRAFT) {
            CHECK(send_json(lm, 0, "{\"t\":\"g.pickBand\",\"band\":1}", now) == SH_LIVE_OK);
        } else if (lm->phase == SH_PHASE_SP_DRAFT) {
            CHECK(send_json(lm, 0, "{\"t\":\"g.pickSp\",\"sp\":2}", now) == SH_LIVE_OK);
        } else if (lm->phase == SH_PHASE_PREP) {
            if (lm->round == 1) {
                CHECK(send_json(lm, 0, "{\"t\":\"g.setSpeed\",\"speed\":4}", now) == SH_LIVE_OK);
            }
            human_play_prep_via_json(lm, 0, now);
            CHECK(lm->phase == SH_PHASE_COMBAT);
            if (lm->round == lm->boss_round) boss_combat_seen = true;
        }

        now += 250;
        sh_live_match_tick(lm, now, capture_emit, &es);
    }
    phases_seen |= (UINT32_C(1) << (uint32_t)lm->phase);

    CHECK(lm->phase == SH_PHASE_ENDED);
    CHECK(boss_combat_seen);
    /* Verify every single phase was visited */
    for (int32_t ph = SH_PHASE_INFO_CHECK; ph <= SH_PHASE_ENDED; ph++) {
        CHECK((phases_seen & (UINT32_C(1) << (uint32_t)ph)) != 0u);
    }
    CHECK(es.count_invalid_json == 0);
    CHECK(es.count_public > 0);
    CHECK(es.count_private > 0);
    CHECK(es.count_b_start > 0);
    CHECK(es.count_snap > 0);
    CHECK(es.count_sync > 0);
    CHECK(es.count_damage > 0);
    CHECK(es.count_result == 1);
    CHECK(strstr(es.last_result, "\"t\":\"m.result\"") != NULL);
    CHECK(strstr(es.last_result, "\"roundsPassed\":") != NULL);

    sh_live_match_destroy(lm);
}

/* =========================================================================
 * Test 3: Full Multi-Round 4-Player Coop Match (1 Human + 3 Bots + Pool)
 * ========================================================================= */

static void test_full_4p_coop_match_with_pool(const TestFixture *f) {
    ShBattlePool *pool = sh_pool_create(4);
    CHECK(pool != NULL);

    ShLiveMatchConfig cfg;
    sh_live_match_config_default(&cfg);
    cfg.match_id = 301u;
    cfg.seed = 7777u;
    cfg.num_players = 4;
    uint32_t pids[4] = { 10u, 20u, 30u, 40u };
    uint8_t bots[4] = { 0u, 1u, 1u, 1u };
    cfg.player_ids = pids;
    cfg.is_bot_flags = bots;
    cfg.catalog = &f->cat;
    cfg.init_item_pool = &f->item_pool;
    cfg.gd = f->gd;
    cfg.chess_def_ids = f->chess_def_ids;
    cfg.shared_grid = &f->grid;
    cfg.battle_pool = pool;
    cfg.max_rounds = 4;
    cfg.boss_round = 4;
    cfg.team_lp = 80;
    cfg.shared_boss_hp = 14000.0;
    cfg.result_ms = 500;
    cfg.start_ms = 20000;

    ShLiveMatch *lm = sh_live_match_create(&cfg);
    CHECK(lm != NULL);

    EmitStats es = {0};
    int64_t now = cfg.start_ms;
    bool saw_boss_round = false;

    for (int32_t iter = 0; iter < 5000 && lm->phase != SH_PHASE_ENDED; iter++) {
        if (lm->phase == SH_PHASE_INFO_CHECK) {
            CHECK(send_json(lm, 0, "{\"t\":\"g.ready\"}", now) == SH_LIVE_OK);
        } else if (lm->phase == SH_PHASE_BAND_DRAFT) {
            CHECK(send_json(lm, 0, "{\"t\":\"g.pickBand\",\"band\":0}", now) == SH_LIVE_OK);
        } else if (lm->phase == SH_PHASE_SP_DRAFT) {
            CHECK(send_json(lm, 0, "{\"t\":\"g.pickSp\",\"sp\":1}", now) == SH_LIVE_OK);
        } else if (lm->phase == SH_PHASE_PREP) {
            if (lm->round == 1) {
                CHECK(send_json(lm, 0, "{\"t\":\"g.setSpeed\",\"speed\":4}", now) == SH_LIVE_OK);
            }
            /* Run bots first so we can verify bots deployed units and refined formation */
            sh_live_match_run_bots(lm, now);
            for (int32_t s = 1; s < 4; s++) {
                CHECK(lm->match.players[s].ready == 1);
                int32_t bcnt = 0;
                for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
                    if (lm->match.players[s].board[i].active) bcnt++;
                }
                CHECK(bcnt > 0);
            }
            human_play_prep_via_json(lm, 0, now);
            CHECK(lm->phase == SH_PHASE_COMBAT);
            if (lm->round == lm->boss_round) saw_boss_round = true;
        }

        now += 250;
        sh_live_match_tick(lm, now, capture_emit, &es);
    }

    CHECK(lm->phase == SH_PHASE_ENDED);
    CHECK(saw_boss_round);
    CHECK(es.count_invalid_json == 0);
    CHECK(es.count_public > 0);
    CHECK(es.count_private > 0);
    CHECK(es.count_b_start > 0);
    CHECK(es.count_snap > 0);
    CHECK(es.count_sync > 0);
    CHECK(es.count_damage > 0);
    CHECK(es.count_ev > 0);
    CHECK(es.count_ext > 0);
    CHECK(es.count_result == 1);
    CHECK(lm->shared_boss_hp < lm->shared_boss_max_hp);

    /* Verify bots scored real kills across the match */
    int32_t bot_kills = lm->seats[1].total_kills + lm->seats[2].total_kills + lm->seats[3].total_kills;
    CHECK(bot_kills > 0);

    sh_live_match_destroy(lm);
    sh_pool_destroy(pool);
}

/* =========================================================================
 * Test 4: ShStateDelta Automatic Delta Compression on m.public & m.private
 * ========================================================================= */

static void test_state_delta_compression(const TestFixture *f) {
    ShStateDelta *sd = sh_delta_create(16);
    CHECK(sd != NULL);

    uint32_t socks[4] = { 101u, 102u, 103u, 104u };
    for (int32_t i = 0; i < 4; i++) {
        CHECK(sh_delta_socket_enable(sd, socks[i], true) == SH_DELTA_OK);
    }

    ShLiveMatchConfig cfg;
    sh_live_match_config_default(&cfg);
    cfg.match_id = 401u;
    cfg.seed = 999u;
    cfg.num_players = 4;
    uint8_t bots[4] = { 1u, 1u, 1u, 1u };
    cfg.is_bot_flags = bots;
    cfg.catalog = &f->cat;
    cfg.init_item_pool = &f->item_pool;
    cfg.gd = f->gd;
    cfg.chess_def_ids = f->chess_def_ids;
    cfg.shared_grid = &f->grid;
    cfg.state_delta = sd;
    cfg.max_rounds = 2;
    cfg.boss_round = 2;
    cfg.result_ms = 200;
    cfg.start_ms = 50000;

    ShLiveMatch *lm = sh_live_match_create(&cfg);
    CHECK(lm != NULL);
    for (int32_t i = 0; i < 4; i++) sh_live_match_bind_socket(lm, i, socks[i]);

    ShDeltaGroup groups[8];
    uint32_t scratch[8];
    uint32_t gcnt = 0;

    /* Initial m.public -> full frame */
    uint64_t snap1 = sh_live_match_intern_public_delta(lm, 50000);
    CHECK(snap1 > 0u);
    CHECK(!sh_delta_snap_is_terminal(sd, snap1));
    CHECK(sh_delta_prepare_batch(sd, SH_STATE_KIND_PUBLIC, snap1, socks, 4,
                                 groups, 8, &gcnt, scratch) == SH_DELTA_OK);
    CHECK(gcnt == 1u);
    CHECK(!groups[0].is_delta);
    CHECK(sh_delta_commit_group(sd, SH_STATE_KIND_PUBLIC, snap1, &groups[0]) == SH_DELTA_OK);
    sh_delta_release_snap(sd, snap1);

    /* Advance 1 step (BAND_DRAFT) -> m.public should delta-compress! */
    sh_live_match_tick(lm, 50100, NULL, NULL);
    uint64_t snap2 = sh_live_match_intern_public_delta(lm, 50100);
    CHECK(snap2 > 0u);
    CHECK(sh_delta_prepare_batch(sd, SH_STATE_KIND_PUBLIC, snap2, socks, 4,
                                 groups, 8, &gcnt, scratch) == SH_DELTA_OK);
    CHECK(gcnt == 1u);
    CHECK(groups[0].is_delta);
    CHECK(sh_delta_commit_group(sd, SH_STATE_KIND_PUBLIC, snap2, &groups[0]) == SH_DELTA_OK);
    sh_delta_release_snap(sd, snap2);

    /* Private delta compression on seat 0 */
    uint64_t p1 = sh_live_match_intern_private_delta(lm, 0);
    CHECK(p1 > 0u);
    CHECK(sh_delta_prepare_batch(sd, SH_STATE_KIND_PRIVATE, p1, &socks[0], 1,
                                 groups, 8, &gcnt, scratch) == SH_DELTA_OK);
    CHECK(gcnt == 1u && !groups[0].is_delta);
    CHECK(sh_delta_commit_group(sd, SH_STATE_KIND_PRIVATE, p1, &groups[0]) == SH_DELTA_OK);
    sh_delta_release_snap(sd, p1);

    /* Mutate seat 0 slightly & re-intern m.private -> delta-compressed! */
    lm->match.players[0].gold += 3;
    lm->seq++;
    uint64_t p2 = sh_live_match_intern_private_delta(lm, 0);
    CHECK(p2 > 0u);
    CHECK(sh_delta_prepare_batch(sd, SH_STATE_KIND_PRIVATE, p2, &socks[0], 1,
                                 groups, 8, &gcnt, scratch) == SH_DELTA_OK);
    CHECK(gcnt == 1u && groups[0].is_delta);
    CHECK(sh_delta_commit_group(sd, SH_STATE_KIND_PRIVATE, p2, &groups[0]) == SH_DELTA_OK);
    sh_delta_release_snap(sd, p2);

    /* Run match to RESULT/ENDED and verify sh_delta_snap_is_terminal == true */
    int64_t now = 50200;
    for (int32_t iter = 0; iter < 3000 && lm->phase != SH_PHASE_ENDED; iter++) {
        now += 300;
        sh_live_match_tick(lm, now, NULL, NULL);
    }
    CHECK(lm->phase == SH_PHASE_ENDED);

    uint64_t snap_end = sh_live_match_intern_public_delta(lm, now);
    CHECK(snap_end > 0u);
    CHECK(sh_delta_snap_is_terminal(sd, snap_end));
    sh_delta_release_snap(sd, snap_end);

    ShDeltaStats dstats;
    sh_delta_get_stats(sd, &dstats);
    CHECK(dstats.delta_frames >= 2u);
    CHECK(dstats.delta_bytes < dstats.full_bytes);

    sh_live_match_destroy(lm);
    sh_delta_destroy(sd);
}

/* =========================================================================
 * Test 5: CRC-32 Mid-Match Checkpoint Save & Restore Determinism
 * ========================================================================= */

static void test_checkpoint_determinism(const TestFixture *f) {
    ShLiveMatchConfig cfg;
    sh_live_match_config_default(&cfg);
    cfg.match_id = 501u;
    cfg.seed = 1337u;
    cfg.num_players = 4;
    uint8_t bots[4] = { 1u, 1u, 1u, 1u };
    cfg.is_bot_flags = bots;
    cfg.catalog = &f->cat;
    cfg.init_item_pool = &f->item_pool;
    cfg.gd = f->gd;
    cfg.chess_def_ids = f->chess_def_ids;
    cfg.shared_grid = &f->grid;
    cfg.max_rounds = 4;
    cfg.boss_round = 4;
    cfg.team_lp = 60;
    cfg.shared_boss_hp = 12000.0;
    cfg.result_ms = 300;
    cfg.start_ms = 1000;

    ShLiveMatch *orig = sh_live_match_create(&cfg);
    CHECK(orig != NULL);

    /* Advance original match until PREP of Round 2 */
    int64_t now = cfg.start_ms;
    for (int32_t iter = 0; iter < 3000; iter++) {
        if (orig->round == 2 && orig->phase == SH_PHASE_PREP) break;
        now += 300;
        sh_live_match_tick(orig, now, NULL, NULL);
    }
    CHECK(orig->round == 2 && orig->phase == SH_PHASE_PREP);

    /* Save CRC-32 checkpoint */
    size_t need = sh_live_match_checkpoint_size(orig);
    CHECK(need > 0u);
    uint8_t *blob = (uint8_t *)malloc(need);
    CHECK(blob != NULL);
    size_t written = 0u;
    CHECK(sh_live_match_checkpoint_save(orig, blob, need, &written) == SH_LIVE_OK);
    CHECK(written == need);

    /* Verify corruption detection */
    blob[written - 5] ^= 0x5Au;
    ShLiveMatch *bad = (ShLiveMatch *)calloc(1u, sizeof(ShLiveMatch));
    CHECK(bad != NULL);
    CHECK(sh_live_match_checkpoint_load(bad, &cfg, blob, written) == SH_LIVE_ERR_CORRUPT);
    free(bad);
    blob[written - 5] ^= 0x5Au; /* restore valid byte */

    /* Restore into a fresh ShLiveMatch */
    ShLiveMatch *restored = (ShLiveMatch *)calloc(1u, sizeof(ShLiveMatch));
    CHECK(restored != NULL);
    CHECK(sh_live_match_checkpoint_load(restored, &cfg, blob, written) == SH_LIVE_OK);
    free(blob);

    /* Advance BOTH orig and restored identically to ENDED */
    int64_t t_orig = now;
    int64_t t_rest = now;
    for (int32_t iter = 0; iter < 4000 && orig->phase != SH_PHASE_ENDED; iter++) {
        t_orig += 300;
        sh_live_match_tick(orig, t_orig, NULL, NULL);
    }
    for (int32_t iter = 0; iter < 4000 && restored->phase != SH_PHASE_ENDED; iter++) {
        t_rest += 300;
        sh_live_match_tick(restored, t_rest, NULL, NULL);
    }

    CHECK(orig->phase == SH_PHASE_ENDED);
    CHECK(restored->phase == SH_PHASE_ENDED);

    char r1[16384], r2[16384];
    size_t l1 = sh_live_match_emit_result_json(orig, r1, sizeof(r1));
    size_t l2 = sh_live_match_emit_result_json(restored, r2, sizeof(r2));
    CHECK(l1 > 0u && l1 < sizeof(r1));
    CHECK(l1 == l2 && memcmp(r1, r2, l1) == 0);
    CHECK(json_is_valid(r1, l1));
    CHECK(orig->team_lp == restored->team_lp);
    CHECK(orig->victory == restored->victory);
    CHECK(orig->rounds_passed == restored->rounds_passed);
    CHECK(fabs(orig->shared_boss_hp - restored->shared_boss_hp) < 1e-9);
    for (int32_t s = 0; s < 4; s++) {
        CHECK(orig->match.players[s].hp == restored->match.players[s].hp);
        CHECK(orig->match.players[s].gold == restored->match.players[s].gold);
        CHECK(orig->match.players[s].level == restored->match.players[s].level);
        CHECK(orig->seats[s].total_kills == restored->seats[s].total_kills);
        CHECK(orig->seats[s].total_leaks == restored->seats[s].total_leaks);
    }

    sh_live_match_destroy(orig);
    sh_live_match_destroy(restored);
}

/* =========================================================================
 * Test 6: Real-Browser S2C Wire Schema Contract (m.public / m.private /
 *         b.start / m.result) & C2S Browser Aliases
 * ========================================================================= */

static void assert_has_all_keys(const char *json, size_t len, const char *const *keys) {
    CHECK(json_is_valid(json, len));
    for (int32_t i = 0; keys[i] != NULL; i++) {
        if (strstr(json, keys[i]) == NULL) {
            fprintf(stderr, "[MISSING KEY] %s\nPayload: %.500s\n", keys[i], json);
            CHECK(strstr(json, keys[i]) != NULL);
        }
        g_pass++;
    }
}

static void test_browser_wire_schema_contract(const TestFixture *f) {
    static const char *const PUBLIC_KEYS[] = {
        "\"t\":\"m.public\"",
        "\"matchId\":\"m_601\"",
        "\"phase\":",
        "\"round\":",
        "\"lastRound\":2",
        "\"deadline\":",
        "\"serverNow\":",
        "\"modeId\":\"mode_single_funny\"",
        "\"difficulty\":\"FUNNY\"",
        "\"experimental\":{\"revivalEnabled\":false,\"disableSharedPool\":false}",
        "\"stageId\":\"act1autochess_m01\"",
        "\"setupRevision\":0",
        "\"rerollVote\":null",
        "\"kickVote\":null",
        "\"speedVote\":{\"agreed\":[",
        "\"voters\":",
        "\"ids\":[\"doc_hero\"]",
        "\"need\":",
        "\"next\":",
        "\"on\":",
        "\"speed\":",
        "\"factions\":[",
        "\"disabledBonds\":[",
        "\"drawnDisabledBonds\":[",
        "\"bannedChess\":[",
        "\"bossId\":\"boss_1\"",
        "\"hiddenBossId\":null",
        "\"bossRound\":2",
        "\"hiddenRound\":null",
        "\"bossPairs\":null",
        "\"spRound\":",
        "\"combatMode\":\"server\"",
        "\"localReplica\":false",
        "\"paused\":false",
        "\"teamLp\":",
        "\"revival\":{\"enabled\":false,\"cost\":10,\"minDonorLp\":11,\"windowOpen\":false,\"deadline\":0,\"matchId\":\"m_601\"",
        "\"eligible\":[]}",
        "\"players\":[{",
        "\"playerId\":\"doc_hero\"",
        "\"seat\":0",
        "\"name\":\"DoctorZero\"",
        "\"isBot\":false",
        "\"connected\":true",
        "\"alive\":true",
        "\"left\":false",
        "\"revived\":false",
        "\"pendingDeath\":false",
        "\"revivalUnavailableReason\":null",
        "\"lp\":",
        "\"hp\":",
        "\"bandId\":",
        "\"bondPlan\":null",
        "\"shopLevel\":",
        "\"level\":",
        "\"gold\":",
        "\"boardCount\":",
        "\"ready\":",
        "\"bonds\":[",
        "\"fieldId\":",
        "\"status\":",
        "\"autoplay\":false",
        "\"fields\":[",
        NULL
    };

    static const char *const PRIVATE_KEYS[] = {
        "\"t\":\"m.private\"",
        "\"playerId\":\"doc_hero\"",
        "\"ack\":",
        "\"seat\":0",
        "\"alive\":true",
        "\"pendingDeath\":false",
        "\"revivalUnavailableReason\":null",
        "\"lp\":",
        "\"funds\":",
        "\"gold\":",
        "\"level\":",
        "\"xp\":",
        "\"bandId\":",
        "\"ready\":",
        "\"canReady\":",
        "\"personalChoice\":null",
        "\"shop\":{\"level\":",
        "\"maxLevel\":6",
        "\"upgradePrice\":",
        "\"refreshPrice\":",
        "\"freeRefreshes\":",
        "\"frozen\":",
        "\"refreshSeq\":",
        "\"specialRefresh\":false",
        "\"specialRefreshArmed\":false",
        "\"layout\":{\"chess\":",
        "\"item\":",
        "\"next\":",
        "\"slots\":[",
        "\"rewardOffer\":null}",
        "\"hand\":[",
        "\"temp\":[",
        "\"board\":[",
        "\"boardOps\":[",
        "\"prepMapChars\":[",
        "\"deployCap\":",
        "\"deployCount\":",
        "\"bonds\":[",
        "\"effects\":[",
        "\"nextEnemies\":[]",
        "\"loadout\":{}",
        "\"skins\":{}",
        "\"ops\":{}",
        "\"standIns\":[]",
        "\"diy\":{}",
        "\"diyBanned\":[]",
        "\"stats\":{\"dmgDealt\":",
        "\"kills\":",
        "\"leaks\":",
        "\"gold\":",
        "\"refreshes\":",
        "\"merges\":",
        NULL
    };

    static const char *const B_START_KEYS[] = {
        "\"t\":\"b.start\"",
        "\"battleId\":\"m_601.",
        "\"fieldId\":\"n:doc_hero\"",
        "\"kind\":",
        "\"spec\":{\"battleId\":",
        "\"stageId\":\"act1autochess_m01\"",
        "\"modeId\":\"mode_single_funny\"",
        "\"difficulty\":\"FUNNY\"",
        "\"round\":",
        "\"seed\":",
        "\"timeLimit\":",
        "\"rect\":{\"r0\":",
        "\"players\":[{\"playerId\":\"doc_hero\"",
        "\"boss\":",
        "\"waves\":[]}",
        "\"authoritative\":false",
        "\"startAt\":",
        "\"serverNow\":",
        "\"elapsed\":",
        "\"speed\":",
        "\"watch\":false",
        "\"done\":",
        NULL
    };

    static const char *const RESULT_KEYS[] = {
        "\"t\":\"m.result\"",
        "\"matchId\":\"m_601\"",
        "\"victory\":",
        "\"roundsPassed\":",
        "\"lastRound\":2",
        "\"hiddenReached\":false",
        "\"hiddenCleared\":false",
        "\"reason\":",
        "\"teamLp\":",
        "\"modeId\":\"mode_single_funny\"",
        "\"difficulty\":\"FUNNY\"",
        "\"stageId\":\"act1autochess_m01\"",
        "\"bossId\":\"boss_1\"",
        "\"hiddenBossId\":null",
        "\"seed\":6060",
        "\"durationMs\":",
        "\"players\":[{\"playerId\":\"doc_hero\"",
        "\"name\":\"DoctorZero\"",
        "\"alive\":",
        "\"lp\":",
        "\"bandId\":\"band_1\"",
        "\"lineup\":[",
        "\"bonds\":[",
        "\"stats\":{\"dmgDealt\":",
        "\"itemsEquipped\":",
        "\"bossDamage\":",
        "\"activatedLayers\":0",
        "\"lpLost\":",
        "\"perfectRounds\":",
        "\"title\":",
        "\"trophies\":",
        "\"reward\":",
        NULL
    };

    ShLiveMatchConfig cfg;
    sh_live_match_config_default(&cfg);
    cfg.match_id = 601u;
    cfg.seed = 6060u;
    cfg.num_players = 1;
    uint32_t pids[1] = { 7001u };
    uint8_t bots[1] = { 0u };
    const char *pid_strs[1] = { "doc_hero" };
    const char *names[1] = { "DoctorZero" };
    cfg.player_ids = pids;
    cfg.is_bot_flags = bots;
    cfg.player_id_strs = pid_strs;
    cfg.player_names = names;
    cfg.catalog = &f->cat;
    cfg.init_item_pool = &f->item_pool;
    cfg.gd = f->gd;
    cfg.chess_def_ids = f->chess_def_ids;
    cfg.shared_grid = &f->grid;
    cfg.max_rounds = 2;
    cfg.boss_round = 2;
    cfg.team_lp = 60;
    cfg.shared_boss_hp = 4000.0;
    cfg.result_ms = 200;
    cfg.start_ms = 1700000000000LL;

    ShLiveMatch *lm = sh_live_match_create(&cfg);
    CHECK(lm != NULL);

    char buf[16384];
    int64_t now = cfg.start_ms;

    /* 1. INFO_CHECK m.public & m.private */
    size_t len = sh_live_match_emit_public_json(lm, now, buf, sizeof(buf));
    CHECK(len > 0u && len < sizeof(buf));
    assert_has_all_keys(buf, len, PUBLIC_KEYS);
    CHECK(strstr(buf, "\"phase\":\"INFO_CHECK\"") != NULL);
    CHECK(strstr(buf, "\"status\":\"deciding\"") != NULL);
    /* Verify size query (cap == 0) & tiny truncation safety */
    CHECK(sh_live_match_emit_public_json(lm, now, NULL, 0u) == len);
    char tiny[16];
    CHECK(sh_live_match_emit_public_json(lm, now, tiny, sizeof(tiny)) == len);
    CHECK(tiny[sizeof(tiny) - 1u] == '\0');

    len = sh_live_match_emit_private_json(lm, 0, buf, sizeof(buf));
    CHECK(len > 0u && len < sizeof(buf));
    assert_has_all_keys(buf, len, PRIVATE_KEYS);
    CHECK(sh_live_match_emit_private_json(lm, 0, NULL, 0u) == len);

    /* 2. Browser g.infoReady -> BAND_DRAFT (must contain "draft":{...}) */
    CHECK(send_json(lm, 0, "{\"t\":\"g.infoReady\",\"rid\":11}", now + 10) == SH_LIVE_OK);
    CHECK(lm->phase == SH_PHASE_BAND_DRAFT);
    CHECK(lm->last_ack[0] == 11u);
    len = sh_live_match_emit_public_json(lm, now + 10, buf, sizeof(buf));
    assert_has_all_keys(buf, len, PUBLIC_KEYS);
    CHECK(strstr(buf, "\"draft\":{\"order\":[\"doc_hero\"]") != NULL);
    CHECK(strstr(buf, "\"turn\":\"doc_hero\"") != NULL);
    CHECK(strstr(buf, "\"picks\":{}") != NULL);

    /* 3. Browser g.band with string bandId -> SP_DRAFT (must contain real official "sp":{...}, NOT placeholder sp_0..sp_3) */
    CHECK(send_json(lm, 0, "{\"t\":\"g.band\",\"bandId\":\"band_1\",\"rid\":12}", now + 20) == SH_LIVE_OK);
    CHECK(lm->phase == SH_PHASE_SP_DRAFT);
    CHECK(lm->seats[0].band_id == 1);
    len = sh_live_match_emit_public_json(lm, now + 20, buf, sizeof(buf));
    assert_has_all_keys(buf, len, PUBLIC_KEYS);
    CHECK(strstr(buf, "\"sp\":{") != NULL);
    CHECK(strstr(buf, "\"sp\":{\"family\":\"standard\"") == NULL);
    CHECK(strstr(buf, "\"id\":\"sp_0\"") == NULL);
    CHECK(strstr(buf, "\"cards\":[{\"idx\":0,\"kind\":") != NULL);
    CHECK(strstr(buf, "\"pickedBy\":") != NULL);
    CHECK(strstr(buf, "\"bandId\":\"band_1\"") != NULL);

    /* 4. SP_DRAFT -> ROUND_START -> PREP */
    CHECK(send_json(lm, 0, "{\"t\":\"g.pickSp\",\"sp\":0,\"rid\":13}", now + 30) == SH_LIVE_OK);
    EmitStats es = {0};
    sh_live_match_tick(lm, now + 40, capture_emit, &es);
    CHECK(lm->phase == SH_PHASE_PREP);

    /* Buy a unit, verify "hand":[{"uid":...}, levelUp via g.levelUp, place via browser g.move nested "to" */
    lm->match.players[0].gold = 30;
    CHECK(send_json(lm, 0, "{\"t\":\"g.buy\",\"slot\":0,\"rid\":14}", now + 50) == SH_LIVE_OK);
    len = sh_live_match_emit_private_json(lm, 0, buf, sizeof(buf));
    assert_has_all_keys(buf, len, PRIVATE_KEYS);
    CHECK(strstr(buf, "\"ack\":14") != NULL);
    CHECK(strstr(buf, "\"hand\":[{\"uid\":") != NULL);

    uint32_t uid = 0u;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (lm->match.players[0].hand[i].active &&
            lm->match.players[0].hand[i].kind == SH_PIECE_CHESS) {
            uid = lm->match.players[0].hand[i].uid;
            break;
        }
    }
    CHECK(uid > 0u);

    char move_cmd[160];
    snprintf(move_cmd, sizeof(move_cmd),
             "{\"t\":\"g.move\",\"uid\":%u,\"to\":{\"area\":\"board\",\"row\":9,\"col\":5},\"dir\":\"LEFT\",\"rid\":15}",
             uid);
    CHECK(send_json(lm, 0, move_cmd, now + 60) == SH_LIVE_OK);
    CHECK(send_json(lm, 0, "{\"t\":\"g.levelUp\",\"rid\":16}", now + 65) == SH_LIVE_OK);
    CHECK(send_json(lm, 0, "{\"t\":\"g.speedVote\",\"agree\":true,\"rid\":17}", now + 70) == SH_LIVE_OK);
    CHECK(lm->combat_speed == 1); /* deferred until next battle start (speedVote.js) */

    len = sh_live_match_emit_private_json(lm, 0, buf, sizeof(buf));
    assert_has_all_keys(buf, len, PRIVATE_KEYS);
    CHECK(strstr(buf, "\"ack\":17") != NULL);
    CHECK(strstr(buf, "\"board\":[{\"uid\":") != NULL);
    CHECK(strstr(buf, "\"row\":9,\"col\":5,\"r\":9,\"c\":5,\"dir\":\"LEFT\"") != NULL);
    CHECK(strstr(buf, "\"deployCount\":1") != NULL);

    /* 5. Ready -> COMBAT (round 1 normal) -> applies speedVote & emits b.start */
    CHECK(send_json(lm, 0, "{\"t\":\"g.ready\",\"rid\":18}", now + 80) == SH_LIVE_OK);
    CHECK(lm->phase == SH_PHASE_COMBAT);
    CHECK(lm->combat_speed == 2);

    len = sh_live_match_emit_b_start_json(lm, 0, now + 80, buf, sizeof(buf));
    CHECK(len > 0u && len < sizeof(buf));
    assert_has_all_keys(buf, len, B_START_KEYS);
    CHECK(strstr(buf, "\"kind\":\"normal\"") != NULL);
    CHECK(sh_live_match_emit_b_start_json(lm, 0, now + 80, NULL, 0u) == len);

    /* Tick through round 1 & boss round 2 until ENDED */
    now += 100;
    bool checked_boss_public = false;
    bool checked_boss_bstart = false;
    for (int32_t iter = 0; iter < 5000 && lm->phase != SH_PHASE_ENDED; iter++) {
        if (lm->phase == SH_PHASE_PREP) {
            CHECK(send_json(lm, 0, "{\"t\":\"g.setSpeed\",\"speed\":4}", now) == SH_LIVE_OK);
            human_play_prep_via_json(lm, 0, now);
            if (lm->round == lm->boss_round) {
                len = sh_live_match_emit_public_json(lm, now, buf, sizeof(buf));
                assert_has_all_keys(buf, len, PUBLIC_KEYS);
                CHECK(strstr(buf, "\"bossHp\":{\"hp\":") != NULL);
                checked_boss_public = true;

                len = sh_live_match_emit_b_start_json(lm, 0, now, buf, sizeof(buf));
                assert_has_all_keys(buf, len, B_START_KEYS);
                CHECK(strstr(buf, "\"kind\":\"boss\"") != NULL);
                CHECK(strstr(buf, "\"boss\":{\"bossId\":\"boss_1\"") != NULL);
                checked_boss_bstart = true;
            }
        }
        now += 250;
        sh_live_match_tick(lm, now, capture_emit, &es);
    }

    CHECK(lm->phase == SH_PHASE_ENDED);
    CHECK(checked_boss_public);
    CHECK(checked_boss_bstart);
    CHECK(es.count_invalid_json == 0);
    CHECK(es.count_b_start >= 2);
    CHECK(es.count_result == 1);

    /* 6. Verify m.result schema & overflow safety */
    len = sh_live_match_emit_result_json(lm, buf, sizeof(buf));
    CHECK(len > 0u && len < sizeof(buf));
    assert_has_all_keys(buf, len, RESULT_KEYS);
    CHECK(sh_live_match_emit_result_json(lm, NULL, 0u) == len);

    sh_live_match_destroy(lm);
}

/* =========================================================================
 * Test 7: Real Official SP_DRAFT, g.bandCmd, Consumables, Hidden Core &
 *         Full 1:1 Combat Attachment (277 Op Kits + 322 Enemies + Systems)
 * ========================================================================= */

static void test_real_sp_draft_rules_and_full_combat_attachment(const TestFixture *f) {
    /* Build a custom ShMatchRulesCatalog with an active g.bandCmd skill */
    ShMatchRulesCatalog *rcat = sh_match_rules_catalog_create_default();
    CHECK(rcat != NULL);
    int32_t amiya_idx = sh_rules_find_band(rcat, "band_amiya");
    CHECK(amiya_idx >= 0);
    ShBandSkillDef *sk = &rcat->bands[amiya_idx].skills[0];
    memset(sk, 0, sizeof(*sk));
    snprintf(sk->effect_id, sizeof(sk->effect_id), "cmd_gain_gold_test");
    sk->type = SH_BAND_SKILL_ACTIVE;
    sk->avail_type = SH_BAND_AVAIL_ROUND_RESET;
    sk->avail_count = 1;
    sk->cost = 0;
    sk->target_type = SH_BAND_TGT_NO_TARGET;
    sk->buff_count = 1;
    snprintf(sk->buffs[0].key, sizeof(sk->buffs[0].key), "skill_gain_gold_cd_by_gold");
    snprintf(sk->buffs[0].bb[0].key, sizeof(sk->buffs[0].bb[0].key), "mingold");
    sk->buffs[0].bb[0].val = 3.0;
    snprintf(sk->buffs[0].bb[1].key, sizeof(sk->buffs[0].bb[1].key), "maxgold");
    sk->buffs[0].bb[1].val = 3.0;
    sk->buffs[0].bb_count = 2;
    rcat->bands[amiya_idx].skill_count = 1;

    /* Prepare a mini GameData with a real official registered operator (Exusiai chess_char_3_01_a) */
    ShGameData *gd = sh_gd_create(16);
    CHECK(gd != NULL);
    int32_t cdef_ids[SH_MAX_CHESS_DEFS];
    for (int32_t i = 0; i < SH_MAX_CHESS_DEFS; i++) cdef_ids[i] = -1;
    static const int32_t rng_rc[16] = { 0,0, 0,1, 0,2, 0,3, -1,1, 1,1, -1,2, 1,2 };
    for (int32_t i = 0; i < f->cat.num_chess; i++) {
        const ShUnitDefEntry *src = sh_gd_get_unit(f->gd, f->chess_def_ids[i]);
        CHECK(src != NULL);
        ShUnitDefEntry e = *src;
        if (i == 0) {
            snprintf(e.id_str, sizeof(e.id_str), "chess_char_3_01_a");
            memcpy(e.rel_range_rc, rng_rc, sizeof(rng_rc));
            e.rel_range_count = 8;
        }
        cdef_ids[i] = sh_gd_register_unit(gd, &e);
    }

    static const char *const kItemIds[6] = {
        "chess_item_1_03_e_a", /* 盟约之币: +1 gold on equip/consume */
        "chess_item_1_04_e_a", /* 随身身份牌: +3 bond layers on equip/consume */
        "chess_item_2_01_e_a",
        "chess_item_2_02_e_a",
        "chess_item_3_01_e_a",
        "chess_item_3_02_e_a"
    };
    static const char *const kBondIds[4] = {
        "lateranoShip", "yanShip", "victoriaShip", "kjeragShip"
    };
    static const char *const kBandIds[2] = { "band_amiya", "band_bldsk" };

    ShLiveMatchConfig cfg;
    sh_live_match_config_default(&cfg);
    cfg.match_id = 701u;
    cfg.seed = 9001u;
    cfg.num_players = 1;
    uint32_t pids[1] = { 8001u };
    uint8_t bots[1] = { 0u };
    cfg.player_ids = pids;
    cfg.is_bot_flags = bots;
    cfg.catalog = &f->cat;
    cfg.init_item_pool = &f->item_pool;
    cfg.gd = gd;
    cfg.chess_def_ids = cdef_ids;
    cfg.shared_grid = &f->grid;
    cfg.rules_catalog = rcat;
    cfg.item_id_strs = kItemIds;
    cfg.bond_id_strs = kBondIds;
    cfg.band_id_strs = kBandIds;
    cfg.num_bands = 2;
    cfg.mode_id = "mode_single_normal";
    cfg.difficulty = "NORMAL";
    cfg.max_rounds = 1;
    cfg.boss_round = 1;
    cfg.hidden_boss_id = "boss_8";
    cfg.hidden_round = 2;
    cfg.team_lp = 40;
    cfg.shared_boss_hp = 500.0; /* easy boss clear to test Hidden Core unlock */
    cfg.result_ms = 200;
    cfg.start_ms = 1000;

    ShLiveMatch *lm = sh_live_match_create(&cfg);
    CHECK(lm != NULL);
    CHECK(lm->rules_rt != NULL);
    CHECK(lm->opkit_registry != NULL);
    int32_t registered_kits = sh_opkit_count(lm->opkit_registry);
    CHECK(registered_kits >= 270);
    CHECK(sh_opkit_find(lm->opkit_registry, NULL, "chess_char_3_01_a") != NULL);

    /* INFO_CHECK -> BAND_DRAFT -> pick official band_amiya -> SP_DRAFT */
    CHECK(send_json(lm, 0, "{\"t\":\"g.ready\"}", 1010) == SH_LIVE_OK);
    CHECK(lm->phase == SH_PHASE_BAND_DRAFT);
    CHECK(send_json(lm, 0, "{\"t\":\"g.band\",\"bandId\":\"band_amiya\"}", 1020) == SH_LIVE_OK);
    CHECK(lm->phase == SH_PHASE_SP_DRAFT);
    CHECK(lm->rules_rt->sp.active);
    CHECK(lm->rules_rt->sp.card_count >= 3);

    /* Verify emitted m.public during SP_DRAFT has REAL official cards (NO sp_0..sp_3!) */
    char pub[16384];
    size_t plen = sh_live_match_emit_public_json(lm, 1025, pub, sizeof(pub));
    CHECK(plen > 0u && plen < sizeof(pub));
    CHECK(json_is_valid(pub, plen));
    CHECK(strstr(pub, "\"id\":\"sp_0\"") == NULL);
    CHECK(strstr(pub, "\"family\":\"standard\"") == NULL);
    CHECK(strstr(pub, "\"cards\":[{\"idx\":0,\"kind\":") != NULL);
    CHECK(strstr(pub, "\"pickedBy\":null") != NULL);

    /* Pick SP card 0 via g.choice -> applies real card effect! */
    CHECK(send_json(lm, 0, "{\"t\":\"g.choice\",\"idx\":0}", 1030) == SH_LIVE_OK);
    CHECK(lm->rules_rt->sp_cards_applied == 1);
    CHECK(lm->phase == SH_PHASE_ROUND_START);

    /* Advance ROUND_START -> PREP */
    sh_live_match_tick(lm, 1040, NULL, NULL);
    CHECK(lm->phase == SH_PHASE_PREP);

    /* Test g.bandCmd active command -> gains +3 gold via sh_band_use_command! */
    int32_t gold_before_cmd = lm->match.players[0].gold;
    CHECK(send_json(lm, 0, "{\"t\":\"g.bandCmd\",\"effectId\":\"cmd_gain_gold_test\",\"rid\":71}", 1050) == SH_LIVE_OK);
    CHECK(lm->match.players[0].gold == gold_before_cmd + 3);
    CHECK(lm->last_ack[0] == 71u);

    /* Buy chess 0 (chess_char_3_01_a, Exusiai) and place on board */
    lm->match.players[0].gold = 30;
    lm->match.players[0].shop[0].kind = SH_SLOT_CHESS;
    lm->match.players[0].shop[0].chess_idx = 0;
    lm->match.players[0].shop[0].price = 2;
    lm->match.players[0].shop[0].bought = 0;
    CHECK(send_json(lm, 0, "{\"t\":\"g.buy\",\"slot\":0}", 1060) == SH_LIVE_OK);
    uint32_t exu_uid = 0u;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (lm->match.players[0].hand[i].active &&
            lm->match.players[0].hand[i].kind == SH_PIECE_CHESS &&
            lm->match.players[0].hand[i].chess_idx == 0) {
            exu_uid = lm->match.players[0].hand[i].uid;
            break;
        }
    }
    CHECK(exu_uid > 0u);
    char cmd[192];
    snprintf(cmd, sizeof(cmd), "{\"t\":\"g.place\",\"uid\":%u,\"r\":10,\"c\":5,\"dir\":\"RIGHT\"}", exu_uid);
    CHECK(send_json(lm, 0, cmd, 1065) == SH_LIVE_OK);

    /* Equip consumable 盟约之币 (chess_item_1_03_e_a) -> +1 gold and consumed! */
    int32_t islot = lm->match.players[0].shop_chess_slots;
    lm->match.players[0].shop[islot].kind = SH_SLOT_ITEM;
    lm->match.players[0].shop[islot].chess_idx = 0; /* chess_item_1_03_e_a */
    lm->match.players[0].shop[islot].price = 1;
    lm->match.players[0].shop[islot].bought = 0;
    snprintf(cmd, sizeof(cmd), "{\"t\":\"g.buy\",\"slot\":%d}", islot);
    CHECK(send_json(lm, 0, cmd, 1070) == SH_LIVE_OK);
    uint32_t coin_uid = 0u;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (lm->match.players[0].hand[i].active &&
            lm->match.players[0].hand[i].kind == SH_PIECE_ITEM &&
            lm->match.players[0].hand[i].chess_idx == 0) {
            coin_uid = lm->match.players[0].hand[i].uid;
            break;
        }
    }
    CHECK(coin_uid > 0u);
    int32_t gold_pre_coin = lm->match.players[0].gold;
    snprintf(cmd, sizeof(cmd), "{\"t\":\"g.equip\",\"uid\":%u,\"targetUid\":%u}", coin_uid, exu_uid);
    CHECK(send_json(lm, 0, cmd, 1075) == SH_LIVE_OK);
    CHECK(lm->match.players[0].gold >= gold_pre_coin + 1);

    /* Equip consumable 随身身份牌 (chess_item_1_04_e_a) -> +3 bond layers on lateranoShip! */
    lm->match.players[0].shop[islot].kind = SH_SLOT_ITEM;
    lm->match.players[0].shop[islot].chess_idx = 1; /* chess_item_1_04_e_a */
    lm->match.players[0].shop[islot].price = 1;
    lm->match.players[0].shop[islot].bought = 0;
    snprintf(cmd, sizeof(cmd), "{\"t\":\"g.buy\",\"slot\":%d}", islot);
    CHECK(send_json(lm, 0, cmd, 1080) == SH_LIVE_OK);
    uint32_t badge_uid = 0u;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (lm->match.players[0].hand[i].active &&
            lm->match.players[0].hand[i].kind == SH_PIECE_ITEM &&
            lm->match.players[0].hand[i].chess_idx == 1) {
            badge_uid = lm->match.players[0].hand[i].uid;
            break;
        }
    }
    CHECK(badge_uid > 0u);
    int32_t lat_bi = sh_rules_find_bond(rcat, "lateranoShip");
    CHECK(lat_bi >= 0);
    int32_t lat_before = lm->rules_rt->seats[0].layers[lat_bi];
    snprintf(cmd, sizeof(cmd), "{\"t\":\"g.equip\",\"uid\":%u,\"targetUid\":%u}", badge_uid, exu_uid);
    CHECK(send_json(lm, 0, cmd, 1085) == SH_LIVE_OK);
    CHECK(lm->rules_rt->seats[0].layers[lat_bi] >= lat_before + 3);

    /* Give enough active bond layers to satisfy sh_hidden_core_check_eligible (>350 solo NORMAL) */
    lm->rules_rt->seats[0].bond_count_bonus[lat_bi] = 3;
    lm->rules_rt->seats[0].layers[lat_bi] = 400;

    /* Enter COMBAT -> verify 1:1 kit + enemy + combat systems attachment! */
    CHECK(send_json(lm, 0, "{\"t\":\"g.ready\"}", 1090) == SH_LIVE_OK);
    CHECK(lm->phase == SH_PHASE_COMBAT);
    CHECK(lm->last_attached_kits >= 1);
    CHECK(lm->last_attached_enemies >= 1);
    CHECK(lm->last_attached_systems >= 1);
    CHECK(lm->battle_kits[0] != NULL && lm->battle_kits[0]->installed);
    CHECK(lm->battle_enemies[0] != NULL);
    CHECK(lm->battle_systems[0] != NULL);

    /* Fast-forward Boss round 1 -> Hidden Core unlocks and extends match to round 2! */
    lm->combat_speed = 4;
    int64_t now = 1090;
    for (int32_t iter = 0; iter < 1500 && lm->phase == SH_PHASE_COMBAT; iter++) {
        now += 250;
        sh_live_match_tick(lm, now, NULL, NULL);
    }
    /* Tick SETTLE -> should unlock Hidden Core and advance to Round 2! */
    if (lm->phase == SH_PHASE_SETTLE) {
        now += 100;
        sh_live_match_tick(lm, now, NULL, NULL);
    }
    CHECK(lm->hidden_core_unlocked == true);
    CHECK(lm->hidden_core_active == true);
    CHECK(lm->round == 2);
    CHECK(lm->max_rounds == 2);

    sh_live_match_destroy(lm);
    sh_gd_destroy(gd);
    sh_match_rules_catalog_destroy(rcat);
}

/* =========================================================================
 * Test 8: Setup Rules, Solo Untimed, Combat Wire Visuals, m.damage & Full g.*
 * ========================================================================= */

static void test_setup_visuals_and_extended_commands(const TestFixture *f) {
    /* Verify auto max_rounds: FUNNY -> 9 (hiddenRound=null), NORMAL -> 14 (hiddenRound=15) */
    ShLiveMatchConfig cfg;
    sh_live_match_config_default(&cfg);
    cfg.match_id = 801u;
    cfg.seed = 8888u;
    cfg.num_players = 1;
    uint32_t pids[1] = { 9001u };
    uint8_t bots[1] = { 0u };
    const char *pid_strs[1] = { "p1" };
    const char *names[1] = { "Doctor One" };
    cfg.player_ids = pids;
    cfg.is_bot_flags = bots;
    cfg.player_id_strs = pid_strs;
    cfg.player_names = names;
    cfg.catalog = &f->cat;
    cfg.init_item_pool = &f->item_pool;
    cfg.gd = f->gd;
    cfg.chess_def_ids = f->chess_def_ids;
    cfg.shared_grid = &f->grid;
    cfg.difficulty = "FUNNY";
    cfg.start_ms = 1000;

    ShLiveMatch *lm = sh_live_match_create(&cfg);
    CHECK(lm != NULL);
    CHECK(lm->max_rounds == 9);
    CHECK(lm->boss_round == 9);
    CHECK(lm->hidden_round == 0);
    CHECK(lm->faction_count == 3);

    /* Solo untimed INFO_CHECK must NOT auto-expire even after +10,000,000 ms */
    sh_live_match_tick(lm, 10000000, NULL, NULL);
    CHECK(lm->phase == SH_PHASE_INFO_CHECK);

    char buf[16384];
    size_t len = sh_live_match_emit_public_json(lm, 1000, buf, sizeof(buf));
    CHECK(len > 0u && json_is_valid(buf, len));
    CHECK(strstr(buf, "\"lastRound\":9") != NULL);
    CHECK(strstr(buf, "\"hiddenRound\":null") != NULL);
    CHECK(strstr(buf, "\"deadline\":0") != NULL);
    CHECK(strstr(buf, "\"fieldId\":null") != NULL);
    CHECK(strstr(buf, "\"fields\":[]") != NULL);
    CHECK(strstr(buf, "\"speedVote\":{\"agreed\":[],\"voters\":1,\"ids\":[\"p1\"],\"need\":1,\"next\":false,\"on\":false,\"speed\":1}") != NULL);

    /* INFO_CHECK commands: g.bondGroup, g.diyChoose (rejects empty/no-choice), g.rerollVote, g.bondPlan, g.diyBring */
    CHECK(send_json(lm, 0, "{\"t\":\"g.bondGroup\",\"idx\":0,\"setupRevision\":0,\"rid\":1}", 1010) == SH_LIVE_OK);
    CHECK(send_json(lm, 0, "{\"t\":\"g.diyChoose\",\"tier\":5,\"charIds\":[],\"rid\":2}", 1011) == SH_LIVE_ERR_BAD_TARGET);
    CHECK(send_json(lm, 0, "{\"t\":\"g.rerollVote\",\"voteId\":1,\"agree\":true,\"rid\":3}", 1012) == SH_LIVE_OK);
    CHECK(lm->setup_revision == 1);
    CHECK(send_json(lm, 0, "{\"t\":\"g.bondPlan\",\"bondId\":\"yanShip\",\"rid\":4}", 1013) == SH_LIVE_OK);
    CHECK(send_json(lm, 0, "{\"t\":\"g.diyBring\",\"slots\":[],\"rid\":5}", 1014) == SH_LIVE_OK);

    /* Move to BAND_DRAFT: untimed, skipsLeft:0, does not auto-expire */
    CHECK(send_json(lm, 0, "{\"t\":\"g.infoReady\",\"rid\":6}", 1020) == SH_LIVE_OK);
    CHECK(lm->phase == SH_PHASE_BAND_DRAFT);
    sh_live_match_tick(lm, 20000000, NULL, NULL);
    CHECK(lm->phase == SH_PHASE_BAND_DRAFT);
    len = sh_live_match_emit_public_json(lm, 20000000, buf, sizeof(buf));
    CHECK(strstr(buf, "\"untimed\":true") != NULL);
    CHECK(strstr(buf, "\"skipsLeft\":{\"p1\":0}") != NULL);
    CHECK(strstr(buf, "\"bondPlan\":\"yanShip\"") != NULL);

    /* Pick band -> SP_DRAFT -> PREP (untimed) */
    CHECK(send_json(lm, 0, "{\"t\":\"g.band\",\"bandId\":\"band_0\",\"rid\":7}", 20000010) == SH_LIVE_OK);
    CHECK(lm->phase == SH_PHASE_SP_DRAFT);
    CHECK(send_json(lm, 0, "{\"t\":\"g.choice\",\"idx\":0,\"rid\":8}", 20000020) == SH_LIVE_OK);
    sh_live_match_tick(lm, 20000030, NULL, NULL);
    CHECK(lm->phase == SH_PHASE_PREP);
    sh_live_match_tick(lm, 30000000, NULL, NULL);
    CHECK(lm->phase == SH_PHASE_PREP); /* solo untimed PREP must not auto-expire */

    /* Verify m.private has layerForecast, diyBring:[] and 10-slot hand */
    len = sh_live_match_emit_private_json(lm, 0, buf, sizeof(buf));
    CHECK(len > 0u && json_is_valid(buf, len));
    CHECK(strstr(buf, "\"diyBring\":[]") != NULL);
    CHECK(strstr(buf, "\"layerForecast\":{\"bonds\":") != NULL);

    /* Test g.speedVote toggle on/off (deferred until next battle start) */
    CHECK(send_json(lm, 0, "{\"t\":\"g.speedVote\",\"agree\":true,\"rid\":9}", 30000010) == SH_LIVE_OK);
    CHECK(lm->combat_speed == 1);
    len = sh_live_match_emit_public_json(lm, 30000010, buf, sizeof(buf));
    CHECK(strstr(buf, "\"agreed\":[\"p1\"]") != NULL);
    CHECK(strstr(buf, "\"next\":true,\"on\":false") != NULL);
    CHECK(send_json(lm, 0, "{\"t\":\"g.speedVote\",\"agree\":false,\"rid\":10}", 30000020) == SH_LIVE_OK);
    CHECK(lm->combat_speed == 1);
    len = sh_live_match_emit_public_json(lm, 30000020, buf, sizeof(buf));
    CHECK(strstr(buf, "\"next\":false,\"on\":false") != NULL);

    /* Buy chess & 2 items, test g.move (area/zone), g.equip + replaceUid, g.unequip, g.destroy, g.art */
    lm->match.players[0].gold = 50;
    CHECK(send_json(lm, 0, "{\"t\":\"g.buy\",\"slot\":0,\"rid\":11}", 30000030) == SH_LIVE_OK);
    uint32_t op_uid = 0u;
    for (int32_t i = 0; i < 10; i++) {
        if (lm->match.players[0].hand[i].active && lm->match.players[0].hand[i].kind == SH_PIECE_CHESS) {
            op_uid = lm->match.players[0].hand[i].uid;
            break;
        }
    }
    CHECK(op_uid > 0u);
    char cbuf[256];
    snprintf(cbuf, sizeof(cbuf), "{\"t\":\"g.move\",\"uid\":%u,\"to\":{\"zone\":\"hand\",\"idx\":7},\"rid\":12}", op_uid);
    CHECK(send_json(lm, 0, cbuf, 30000040) == SH_LIVE_OK);
    CHECK(lm->match.players[0].hand[7].active && lm->match.players[0].hand[7].uid == op_uid);
    snprintf(cbuf, sizeof(cbuf), "{\"t\":\"g.move\",\"uid\":%u,\"to\":{\"area\":\"board\",\"row\":9,\"col\":5},\"dir\":\"RIGHT\",\"rid\":13}", op_uid);
    CHECK(send_json(lm, 0, cbuf, 30000050) == SH_LIVE_OK);

    /* Equip item1, replace with item2 via replaceUid, then unequip, then art/destroy */
    int32_t islot = lm->match.players[0].shop_chess_slots;
    lm->match.players[0].shop[islot].kind = SH_SLOT_ITEM;
    lm->match.players[0].shop[islot].chess_idx = 0;
    lm->match.players[0].shop[islot].price = 1;
    lm->match.players[0].shop[islot].bought = 0;
    snprintf(cbuf, sizeof(cbuf), "{\"t\":\"g.buy\",\"slot\":%d}", islot);
    CHECK(send_json(lm, 0, cbuf, 30000060) == SH_LIVE_OK);
    uint32_t item1_uid = 0u;
    for (int32_t i = 0; i < 10; i++) {
        if (lm->match.players[0].hand[i].active &&
            lm->match.players[0].hand[i].kind == SH_PIECE_ITEM &&
            lm->match.players[0].hand[i].uid > item1_uid) {
            item1_uid = lm->match.players[0].hand[i].uid;
        }
    }
    CHECK(item1_uid > 0u);
    snprintf(cbuf, sizeof(cbuf), "{\"t\":\"g.equip\",\"itemUid\":%u,\"targetUid\":%u}", item1_uid, op_uid);
    CHECK(send_json(lm, 0, cbuf, 30000070) == SH_LIVE_OK);

    lm->match.players[0].shop[islot].kind = SH_SLOT_ITEM;
    lm->match.players[0].shop[islot].chess_idx = 1;
    lm->match.players[0].shop[islot].price = 1;
    lm->match.players[0].shop[islot].bought = 0;
    snprintf(cbuf, sizeof(cbuf), "{\"t\":\"g.buy\",\"slot\":%d}", islot);
    CHECK(send_json(lm, 0, cbuf, 30000080) == SH_LIVE_OK);
    uint32_t item2_uid = 0u;
    for (int32_t i = 0; i < 10; i++) {
        if (lm->match.players[0].hand[i].active &&
            lm->match.players[0].hand[i].kind == SH_PIECE_ITEM &&
            lm->match.players[0].hand[i].uid > item2_uid) {
            item2_uid = lm->match.players[0].hand[i].uid;
        }
    }
    CHECK(item2_uid > 0u);
    uint32_t eq1_synth = op_uid * 10u + 1u;
    snprintf(cbuf, sizeof(cbuf), "{\"t\":\"g.equip\",\"itemUid\":%u,\"targetUid\":%u,\"replaceUid\":%u}", item2_uid, op_uid, eq1_synth);
    CHECK(send_json(lm, 0, cbuf, 30000090) == SH_LIVE_OK);
    /* Unequip the replaced item */
    snprintf(cbuf, sizeof(cbuf), "{\"t\":\"g.unequip\",\"itemUid\":%u}", eq1_synth);
    CHECK(send_json(lm, 0, cbuf, 30000100) == SH_LIVE_OK);
    /* Destroy one item in hand & use g.art on the other */
    uint32_t h_items[2] = { 0u, 0u };
    int32_t hi_cnt = 0;
    for (int32_t i = 0; i < 10 && hi_cnt < 2; i++) {
        if (lm->match.players[0].hand[i].active && lm->match.players[0].hand[i].kind == SH_PIECE_ITEM) {
            h_items[hi_cnt++] = lm->match.players[0].hand[i].uid;
        }
    }
    CHECK(hi_cnt == 2);
    snprintf(cbuf, sizeof(cbuf), "{\"t\":\"g.destroy\",\"uid\":%u}", h_items[0]);
    CHECK(send_json(lm, 0, cbuf, 30000110) == SH_LIVE_OK);
    snprintf(cbuf, sizeof(cbuf), "{\"t\":\"g.art\",\"itemUid\":%u,\"row\":9,\"col\":5,\"dir\":\"RIGHT\"}", h_items[1]);
    CHECK(send_json(lm, 0, cbuf, 30000120) == SH_LIVE_OK);

    /* Test g.pause (rejected in PREP, allowed in solo COMBAT), g.peek, g.autoplay, g.unitStats, g.sim... */
    CHECK(send_json(lm, 0, "{\"t\":\"g.pause\",\"on\":true}", 30000130) == SH_LIVE_ERR_WRONG_PHASE);
    CHECK(lm->paused == false);
    CHECK(send_json(lm, 0, "{\"t\":\"g.peek\",\"open\":true}", 30000150) == SH_LIVE_OK);
    CHECK(send_json(lm, 0, "{\"t\":\"g.sim\",\"local\":false}", 30000160) == SH_LIVE_OK);
    CHECK(send_json(lm, 0, "{\"t\":\"g.unitStats\",\"seq\":99}", 30000170) == SH_LIVE_OK);
    CHECK(send_json(lm, 0, "{\"t\":\"g.revive\",\"playerId\":\"p1\",\"round\":1,\"matchId\":\"m_801\"}", 30000180) == SH_LIVE_ERR_WRONG_PHASE);
    CHECK(send_json(lm, 0, "{\"t\":\"g.offer\",\"offerId\":\"o1\",\"idx\":0}", 30000190) == SH_LIVE_ERR_WRONG_PHASE);
    CHECK(send_json(lm, 0, "{\"t\":\"g.offerRefresh\",\"offerId\":\"o1\",\"idx\":0}", 30000200) == SH_LIVE_ERR_WRONG_PHASE);
    CHECK(send_json(lm, 0, "{\"t\":\"g.reward\",\"idx\":0}", 30000210) == SH_LIVE_ERR_BAD_TARGET);

    /* Ready -> COMBAT: verify g.pause works in solo COMBAT, m.field normal rect {9,12,0,10} */
    CHECK(send_json(lm, 0, "{\"t\":\"g.ready\",\"ready\":true}", 30000220) == SH_LIVE_OK);
    CHECK(lm->phase == SH_PHASE_COMBAT);
    CHECK(send_json(lm, 0, "{\"t\":\"g.pause\",\"on\":true}", 30000225) == SH_LIVE_OK);
    CHECK(lm->paused == true);
    CHECK(send_json(lm, 0, "{\"t\":\"g.pause\",\"on\":false}", 30000230) == SH_LIVE_OK);
    CHECK(lm->paused == false);
    len = sh_live_match_emit_field_json(lm, 0, buf, sizeof(buf));
    CHECK(len > 0u && json_is_valid(buf, len));
    CHECK(strstr(buf, "\"rect\":{\"r0\":9,\"r1\":12,\"c0\":0,\"c1\":10}") != NULL);

    /* Check NORMAL auto max_rounds == 14, hidden_round == 15 */
    sh_live_match_destroy(lm);
    cfg.difficulty = "NORMAL";
    cfg.mode_id = NULL;
    ShLiveMatch *lm_n = sh_live_match_create(&cfg);
    CHECK(lm_n != NULL);
    CHECK(lm_n->max_rounds == 14);
    CHECK(lm_n->boss_round == 14);
    CHECK(lm_n->hidden_round == 15);
    sh_live_match_destroy(lm_n);
}

/* =========================================================================
 * Benchmark: 100 Full Multi-Round 4-Player Bot Matches (Throughput & RSS)
 * ========================================================================= */

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static long read_rss_kb(void) {
    FILE *fp = fopen("/proc/self/statm", "r");
    if (!fp) return 0;
    long size_pages = 0, rss_pages = 0;
    int ok = fscanf(fp, "%ld %ld", &size_pages, &rss_pages);
    fclose(fp);
    if (ok != 2) return 0;
    return rss_pages * 4L; /* 4 KiB pages on Linux */
}

static void bench_100_4p_bot_matches(const TestFixture *f) {
    const int32_t NUM_MATCHES = 100;
    const int32_t MAX_ROUNDS = 5;

    ShBattlePool *pool = sh_pool_create(4);
    CHECK(pool != NULL);

    uint8_t bots[4] = { 1u, 1u, 1u, 1u };
    int32_t total_rounds = 0;
    int32_t total_kills = 0;
    int32_t total_victories = 0;
    int32_t total_refine_moves = 0;

    double t0 = now_sec();

    for (int32_t m = 0; m < NUM_MATCHES; m++) {
        ShLiveMatchConfig cfg;
        sh_live_match_config_default(&cfg);
        cfg.match_id = (uint32_t)(1000 + m);
        cfg.seed = (uint32_t)(50000 + m * 17);
        cfg.num_players = 4;
        cfg.is_bot_flags = bots;
        cfg.catalog = &f->cat;
        cfg.init_item_pool = &f->item_pool;
        cfg.gd = f->gd;
        cfg.chess_def_ids = f->chess_def_ids;
        cfg.shared_grid = &f->grid;
        cfg.battle_pool = pool;
        cfg.max_rounds = MAX_ROUNDS;
        cfg.boss_round = MAX_ROUNDS;
        cfg.team_lp = 120;
        cfg.shared_boss_hp = 12000.0;
        cfg.max_ticks_per_step = 0; /* fast-forward combat */
        cfg.result_ms = 100;
        cfg.start_ms = 0;

        ShLiveMatch *lm = sh_live_match_create(&cfg);
        CHECK(lm != NULL);
        lm->combat_speed = 4;

        int64_t now = 0;
        for (int32_t iter = 0; iter < 500 && lm->phase != SH_PHASE_ENDED; iter++) {
            now += (lm->phase == SH_PHASE_COMBAT) ? 5000 : 100;
            sh_live_match_tick(lm, now, NULL, NULL);
        }
        CHECK(lm->phase == SH_PHASE_ENDED);

        total_rounds += lm->round;
        if (lm->victory) total_victories++;
        for (int32_t s = 0; s < 4; s++) {
            total_kills += lm->seats[s].total_kills;
            total_refine_moves += lm->seats[s].bot_refine_moves;
        }
        sh_live_match_destroy(lm);
    }

    double elapsed = now_sec() - t0;
    long rss_kb = read_rss_kb();
    double matches_per_sec = (elapsed > 0.0) ? ((double)NUM_MATCHES / elapsed) : 0.0;
    double battles_per_sec = (elapsed > 0.0) ? ((double)(total_rounds * 4) / elapsed) : 0.0;

    printf("[BENCH] %d full 4p bot matches (%d rounds, %d battles, %d kills, %d refine_moves, %d victories)\n",
           NUM_MATCHES, total_rounds, total_rounds * 4, total_kills, total_refine_moves, total_victories);
    printf("[BENCH] elapsed=%.3fs  throughput=%.1f matches/s  (%.1f battles/s)  RSS=%.2f MiB\n",
           elapsed, matches_per_sec, battles_per_sec, (double)rss_kb / 1024.0);

    CHECK(total_rounds >= NUM_MATCHES);
    CHECK(total_kills > 0);
    sh_pool_destroy(pool);
}

int main(void) {
    TestFixture f;
    fixture_init(&f);

    test_commands_and_json_routing(&f);
    printf("[OK] Test 1: Raw JSON g.* parser & all 16 command handlers\n");

    test_full_solo_match(&f);
    printf("[OK] Test 2: Full multi-round solo match (INFO_CHECK -> BOSS -> ENDED)\n");

    test_full_4p_coop_match_with_pool(&f);
    printf("[OK] Test 3: Full multi-round 4p coop match (1 human + 3 bots + ShBattlePool)\n");

    test_state_delta_compression(&f);
    printf("[OK] Test 4: ShStateDelta automatic delta compression (m.public & m.private)\n");

    test_checkpoint_determinism(&f);
    printf("[OK] Test 5: CRC-32 mid-match checkpoint save & restore determinism\n");

    test_browser_wire_schema_contract(&f);
    printf("[OK] Test 6: Real-browser S2C wire schema contract (m.public/m.private/b.start/m.result)\n");

    test_real_sp_draft_rules_and_full_combat_attachment(&f);
    printf("[OK] Test 7: Real official SP_DRAFT, g.bandCmd, consumables, Hidden Core & 1:1 combat attachment\n");

    test_setup_visuals_and_extended_commands(&f);
    printf("[OK] Test 8: Setup rules, solo untimed, combat wire visuals, m.damage & full g.* commands\n");

    bench_100_4p_bot_matches(&f);

    fixture_destroy(&f);
    printf("[PASS] test_live_match: %d checks passed!\n", g_pass);
    return 0;
}
