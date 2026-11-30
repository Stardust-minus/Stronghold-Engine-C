/* test/c/test_match_rules.c — Pure-C23 Verification Suite for Complete Match Gameplay Rules */

#define _POSIX_C_SOURCE 200809L

#include "stronghold/sh_match_rules.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        g_failures++; \
        return 1; \
    } \
} while (0)

static void setup_basic_match(ShMatchCatalog *mcat, ShMatchState *ms, int32_t num_players, uint32_t seed) {
    sh_match_catalog_default(mcat);
    mcat->num_chess = 12;
    for (int32_t i = 0; i < mcat->num_chess; i++) {
        mcat->chess[i].tier = (uint8_t)((i % 6) + 1);
        mcat->chess[i].price = (uint8_t)((i % 5) + 1);
        mcat->chess[i].sell_price = 1;
        mcat->chess[i].elite_sell = 3;
        mcat->chess[i].pool_copies = 12;
        mcat->chess[i].merge_count = 3;
        mcat->chess[i].position = 0;
        mcat->chess[i].bond_count = 1;
        mcat->chess[i].bonds[0] = (uint8_t)(i % 8);
    }
    uint32_t pids[SH_MAX_PLAYER_CAPACITY];
    uint8_t bots[SH_MAX_PLAYER_CAPACITY];
    for (int32_t i = 0; i < num_players; i++) {
        pids[i] = (uint32_t)(100 + i);
        bots[i] = (uint8_t)(i >= 2 ? 1 : 0);
    }
    sh_match_init(ms, mcat, 1u, seed, num_players, pids, bots, NULL, NULL);
    ms->round = 1;
    for (int32_t i = 0; i < num_players; i++) {
        ms->players[i].gold = 10;
        ms->players[i].level = 4;
        ms->players[i].deploy_cap = 8;
        ms->players[i].shop_chess_slots = 5;
        ms->players[i].shop_item_slots = 1;
        for (int32_t s = 0; s < 5; s++) {
            ms->players[i].shop[s].kind = SH_SLOT_CHESS;
            ms->players[i].shop[s].chess_idx = (int16_t)s;
            ms->players[i].shop[s].price = mcat->chess[s].price;
            ms->players[i].shop[s].bought = 0;
            ms->players[i].shop[s].locked = 0;
        }
        ms->players[i].shop[5].kind = SH_SLOT_ITEM;
        ms->players[i].shop[5].chess_idx = 0;
        ms->players[i].shop[5].price = 2;
        ms->players[i].shop[5].bought = 0;
    }
}

static ShMatchUnit *place_board_chess(ShMatchState *ms, int32_t seat, int32_t chess_idx,
                                      int8_t r, int8_t c, uint8_t dir, uint8_t star) {
    ShMatchPlayer *pl = &ms->players[seat];
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (!pl->board[i].active) {
            ShMatchUnit *u = &pl->board[i];
            memset(u, 0, sizeof(*u));
            u->uid = ++ms->next_uid;
            u->chess_idx = (int16_t)chess_idx;
            for (int32_t k = 0; k < SH_MATCH_MAX_EQUIP; k++) u->items[k] = -1;
            u->r = r; u->c = c; u->dir = dir; u->star = star;
            u->kind = SH_PIECE_CHESS;
            u->active = 1;
            return u;
        }
    }
    return NULL;
}

static int32_t count_hand_kind(const ShMatchPlayer *pl, uint8_t kind) {
    int32_t n = 0;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++)
        if (pl->hand[i].active && pl->hand[i].kind == kind) n++;
    for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++)
        if (pl->bench[i].active && pl->bench[i].kind == kind) n++;
    return n;
}

/* =========================================================================
 * Test 1: Real SP_DRAFT (机变) System + Browser JSON Schema
 * ========================================================================= */
static int test_sp_draft_system(void) {
    ShMatchRulesCatalog *cat = sh_match_rules_catalog_create_default();
    CHECK(cat != NULL, "default catalog created");

    /* Verify multi-round bounty battle rewrite (99 -> 2) */
    int32_t multi_bi = sh_rules_find_bounty(cat, "bounty_multi_1");
    CHECK(multi_bi >= 0, "multi-round bounty found");
    CHECK(sh_sp_bounty_battles(&cat->sp.bounties[multi_bi]) == 2, "multi-round bounty lasts 2 battles");

    ShMatchCatalog mcat;
    ShMatchState ms;
    setup_basic_match(&mcat, &ms, 4, 42u);
    ShMatchRulesRuntime *rt = sh_match_rules_runtime_create(cat, &ms, 42u, "mode_multi_hard", "act1autochess_m01");
    CHECK(rt != NULL, "runtime created");

    /* Enter R11 draft with humans_first=true (seats 0,1 human; 2,3 bot) */
    CHECK(sh_sp_draft_enter(rt, 11, false, false, true), "R11 SP_DRAFT opened");
    CHECK(rt->sp.active && !rt->sp.done, "SP_DRAFT active");
    CHECK(rt->sp.card_count == 6, "co-op SP_DRAFT has 6 cards");
    CHECK(rt->sp.order_count == 4, "4 seats in order");
    /* First 2 in order must be humans (seats 0 or 1), last 2 bots (seats 2 or 3) */
    CHECK(ms.players[rt->sp.order[0]].is_bot == 0 && ms.players[rt->sp.order[1]].is_bot == 0, "humans pick first");
    CHECK(ms.players[rt->sp.order[2]].is_bot == 1 && ms.players[rt->sp.order[3]].is_bot == 1, "bots pick last");

    /* Out-of-turn pick rejected */
    int32_t first_seat = sh_sp_draft_turn(&rt->sp);
    CHECK(first_seat == rt->sp.order[0], "first turn matches order[0]");
    int32_t other_seat = rt->sp.order[1];
    CHECK(sh_sp_draft_pick(rt, other_seat, 0) == SH_MATCH_ERR_BAD_TARGET, "out-of-turn pick rejected");

    /* Pick all 4 turns using AI picker */
    for (int32_t step = 0; step < 4; step++) {
        int32_t turn = sh_sp_draft_turn(&rt->sp);
        CHECK(turn == rt->sp.order[step], "turn advances in order");
        int32_t ai_pick = sh_sp_draft_ai_pick(rt, turn);
        CHECK(ai_pick >= 0 && ai_pick < rt->sp.card_count, "AI pick valid");
        CHECK(sh_sp_draft_pick(rt, turn, ai_pick) == SH_MATCH_OK, "SP pick succeeded");
        if (step == 0) {
            /* Taken card cannot be picked again in non-repeat mode */
            CHECK(!sh_sp_draft_card_available(rt, ai_pick, rt->sp.order[1]), "taken card locked");
        }
    }
    CHECK(rt->sp.done && sh_sp_draft_turn(&rt->sp) == -1, "SP_DRAFT done after all seats pick");

    /* Verify browser-exact m.public.sp JSON schema */
    const char *pids[4] = { "alice", "bob", "bot1", "bot2" };
    char jbuf[8192];
    size_t needed = sh_match_rules_emit_sp_draft_json(rt, pids, NULL, 0);
    size_t written = sh_match_rules_emit_sp_draft_json(rt, pids, jbuf, sizeof(jbuf));
    CHECK(needed == written && written > 100 && written < sizeof(jbuf), "sp JSON exact size");
    CHECK(strstr(jbuf, "\"family\":\"") != NULL, "JSON has family");
    CHECK(strstr(jbuf, "\"name\":\"") != NULL, "JSON has Chinese family name");
    CHECK(strstr(jbuf, "\"desc\":\"") != NULL, "JSON has desc");
    CHECK(strstr(jbuf, "\"eventId\":") != NULL, "JSON has eventId");
    CHECK(strstr(jbuf, "\"cards\":[") != NULL, "JSON has cards[]");
    CHECK(strstr(jbuf, "\"pickedBy\":\"alice\"") != NULL || strstr(jbuf, "\"pickedBy\":\"bob\"") != NULL, "JSON has pickedBy");
    CHECK(strstr(jbuf, "\"order\":[") != NULL, "JSON has order[]");
    CHECK(strstr(jbuf, "\"turn\":null") != NULL, "JSON turn is null when done");
    CHECK(strstr(jbuf, "\"picks\":{") != NULL, "JSON has picks{}");
    CHECK(strstr(jbuf, "\"taken\":{") != NULL, "JSON has taken{}");

    /* Test concurrent draft mode (expanded rooms) */
    CHECK(sh_sp_draft_enter(rt, 3, true, true, false), "concurrent R3 draft opened");
    CHECK(rt->sp.concurrent && sh_sp_draft_turn(&rt->sp) == -1, "concurrent draft has null turn");
    CHECK(sh_sp_draft_pick(rt, 3, 2) == SH_MATCH_OK, "seat 3 can pick immediately in concurrent draft");
    CHECK(sh_sp_draft_pick(rt, 0, 0) == SH_MATCH_OK, "seat 0 picks in concurrent draft");

    /* Test direct gameplay effects of all tactic card types */
    int32_t g0_before = ms.players[0].gold, g1_before = ms.players[1].gold;
    ShSpDraftCard wealth = { .kind = SH_SP_CARD_TACTIC, .id = "allybuff_select_3", .name = "财富", .team = true };
    CHECK(sh_sp_draft_apply_card(rt, 0, &wealth), "apply team wealth tactic");
    CHECK(ms.players[0].gold == g0_before + 1 && ms.players[1].gold == g1_before + 1, "team wealth gave +1 gold to all alive seats");

    ShSpDraftCard supply_ref = { .kind = SH_SP_CARD_TACTIC, .id = "allybuff_select_4", .name = "补给", .team = true };
    CHECK(sh_sp_draft_apply_card(rt, 0, &supply_ref), "apply team free refresh tactic");
    CHECK(ms.players[0].free_refreshes == 2 && ms.players[2].free_refreshes == 2, "team +2 free refreshes");

    ShSpDraftCard oath = { .kind = SH_SP_CARD_TACTIC, .id = "allybuff_select_2_2", .name = "诗怀雅的盟誓", .team = true };
    CHECK(sh_sp_draft_apply_card(rt, 0, &oath), "apply bond layer tactic");
    int32_t yan_i = sh_rules_find_bond(cat, "yanShip");
    int32_t inv_i = sh_rules_find_bond(cat, "investShip");
    CHECK(rt->seats[0].layers[yan_i] == 10 && rt->seats[0].layers[inv_i] == 10, "oath added +10 layers without activation");
    CHECK(rt->seats[1].layers[yan_i] == 10, "oath applied to teammates too");

    int32_t items_before = count_hand_kind(&ms.players[0], SH_PIECE_ITEM);
    ShSpDraftCard equip_t = { .kind = SH_SP_CARD_TACTIC, .id = "allybuff_select_1", .name = "列装", .team = false };
    CHECK(sh_sp_draft_apply_card(rt, 0, &equip_t), "apply gain equip tactic");
    CHECK(count_hand_kind(&ms.players[0], SH_PIECE_ITEM) == items_before + 2, "列装 granted 2 items");

    ShSpDraftCard elite_t = { .kind = SH_SP_CARD_TACTIC, .id = "allybuff_select_6", .name = "升华", .team = false };
    CHECK(sh_sp_draft_apply_card(rt, 0, &elite_t), "apply next-buy-elite tactic");
    ShMatchUnit *bought = place_board_chess(&ms, 0, 1, 9, 2, SH_DIR_RIGHT, 1);
    ShRuleEvent buy_ev = { .round = 1, .kind = SH_PIECE_CHESS, .piece_uid = bought->uid, .def_idx = 1 };
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_BUY, &buy_ev);
    CHECK(bought->star == 2, "升华 promoted next bought operator to elite");

    ShSpDraftCard heal_t = { .kind = SH_SP_CARD_TACTIC, .id = "allybuff_select_11", .name = "自愈", .team = false };
    CHECK(sh_sp_draft_apply_card(rt, 0, &heal_t), "apply combat modifier tactic");
    CHECK(rt->seats[0].effect_count > 0 && fabs(rt->seats[0].effects[rt->seats[0].effect_count - 1].ally_heal_on_dmg - 50.0) < 1e-9,
          "自愈 stored battle heal_on_dmg = 50");

    /* Test 教鞭 personal bounty choice */
    CHECK(sh_sp_offer_bounty_choice(rt, 0, "chess_item_6_03_m") == SH_MATCH_OK, "offer personal bounty choice");
    CHECK(rt->seats[0].personal_choice.active && rt->seats[0].personal_choice.card_count == 3, "3 training cards offered");
    int32_t bcnt_before = rt->seats[0].bounty_count;
    CHECK(sh_sp_pick_personal_choice(rt, 0, 1, rt->seats[0].personal_choice.id) == SH_MATCH_OK, "pick personal bounty");
    CHECK(!rt->seats[0].personal_choice.active && rt->seats[0].bounty_count == bcnt_before + 1, "personal bounty added");

    sh_match_rules_runtime_destroy(rt);
    sh_match_rules_catalog_destroy(cat);
    return 0;
}

/* =========================================================================
 * Test 2: All 40 Official Bands & Active Band Commands
 * ========================================================================= */
static int test_all_40_bands_and_commands(void) {
    ShMatchRulesCatalog *cat = sh_match_rules_catalog_create_default();
    CHECK(cat != NULL && cat->band_count == 40, "default catalog has all 40 official bands");

    ShMatchCatalog mcat;
    ShMatchState ms;
    setup_basic_match(&mcat, &ms, 4, 100u);
    ShMatchRulesRuntime *rt = sh_match_rules_runtime_create(cat, &ms, 100u, "mode_multi_normal", "act1autochess_m01");

    /* Sweep all 40 official bands through full round lifecycle hooks */
    for (int32_t b = 0; b < cat->band_count; b++) {
        CHECK(sh_match_rules_set_band(rt, 0, cat->bands[b].band_id), "set band succeeded");
        CHECK(ms.players[0].hp == cat->bands[b].total_hp, "starting HP matches band totalHp");
        ShRuleEvent ev = { .round = 1, .income = 5, .price = 3, .gain = 1, .amount = 5, .level = 2, .kind = SH_PIECE_CHESS, .def_idx = 0 };
        sh_match_rules_dispatch(rt, 0, SH_RHOOK_ROUND_START, &ev);
        sh_match_rules_dispatch(rt, 0, SH_RHOOK_INCOME, &ev);
        sh_match_rules_dispatch(rt, 0, SH_RHOOK_PREP_START, &ev);
        sh_match_rules_dispatch(rt, 0, SH_RHOOK_REFRESH, &ev);
        sh_match_rules_dispatch(rt, 0, SH_RHOOK_PRICE, &ev);
        sh_match_rules_dispatch(rt, 0, SH_RHOOK_BUY, &ev);
        sh_match_rules_dispatch(rt, 0, SH_RHOOK_SPEND, &ev);
        sh_match_rules_dispatch(rt, 0, SH_RHOOK_LEVEL_UP, &ev);
        sh_match_rules_dispatch(rt, 0, SH_RHOOK_PREP_END, &ev);
    }

    /* Targeted verification of key bands */
    setup_basic_match(&mcat, &ms, 4, 200u);
    sh_match_rules_runtime_destroy(rt);
    rt = sh_match_rules_runtime_create(cat, &ms, 200u, "mode_multi_normal", "act1autochess_m01");

    /* 歌利亚: 45 HP */
    CHECK(sh_match_rules_set_band(rt, 0, "band_sarkazb") && ms.players[0].hp == 45, "band_sarkazb HP == 45");

    /* 老鲤: R1=0, R2=0, R3=15 income + R3 pool chess */
    CHECK(sh_match_rules_set_band(rt, 0, "band_lmlee"), "set band_lmlee");
    ms.round = 1; ShRuleEvent inc = { .round = 1, .income = 6 };
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_INCOME, &inc); CHECK(inc.income == 0, "lmlee R1 income == 0");
    ms.round = 2; inc.income = 6;
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_INCOME, &inc); CHECK(inc.income == 0, "lmlee R2 income == 0");
    ms.round = 3; inc.income = 6;
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_INCOME, &inc); CHECK(inc.income == 15, "lmlee R3 income == 15");
    int32_t hc0 = count_hand_kind(&ms.players[0], SH_PIECE_CHESS);
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_PREP_START, &inc);
    CHECK(count_hand_kind(&ms.players[0], SH_PIECE_CHESS) == hc0 + 2, "lmlee R3 prep_start granted 2 pool chess");

    /* 坎诺特: keeps funds + interest bonus */
    CHECK(sh_match_rules_set_band(rt, 1, "band_cannot"), "set band_cannot");
    CHECK(sh_band_keeps_funds(rt, 1), "cannot keeps funds");
    CHECK(!sh_band_keeps_funds(rt, 0), "lmlee does not keep funds");
    ms.players[1].gold = 10; inc.income = 5;
    sh_match_rules_dispatch(rt, 1, SH_RHOOK_INCOME, &inc);
    CHECK(inc.income == 6, "cannot +1 interest on >=5 leftover gold");

    /* 绮良: spend 20 -> random chess */
    CHECK(sh_match_rules_set_band(rt, 2, "band_kirara"), "set band_kirara");
    int32_t k_before = count_hand_kind(&ms.players[2], SH_PIECE_CHESS);
    ShRuleEvent sp_ev = { .round = 3, .amount = 20 };
    sh_match_rules_dispatch(rt, 2, SH_RHOOK_SPEND, &sp_ev);
    CHECK(count_hand_kind(&ms.players[2], SH_PIECE_CHESS) == k_before + 1, "kirara spend 20 granted 1 chess");

    /* 休露丝: first kjeragShip chess costs 1, second buy stays full price */
    CHECK(sh_match_rules_set_band(rt, 3, "band_sciurus"), "set band_sciurus");
    int32_t kj_bi = sh_rules_find_bond(cat, "kjeragShip");
    mcat.chess[2].bonds[0] = (uint8_t)kj_bi;
    ShRuleEvent pr_ev = { .round = 3, .kind = SH_PIECE_CHESS, .def_idx = 2, .price = 4 };
    sh_match_rules_dispatch(rt, 3, SH_RHOOK_PRICE, &pr_ev);
    CHECK(pr_ev.price == 1, "sciurus first kjeragShip costs 1");
    sh_match_rules_dispatch(rt, 3, SH_RHOOK_BUY, &pr_ev);
    pr_ev.price = 4;
    sh_match_rules_dispatch(rt, 3, SH_RHOOK_PRICE, &pr_ev);
    CHECK(pr_ev.price == 4, "sciurus second kjeragShip same round costs full 4");

    /* 贾维: every 6 refreshes -> siracusaShip chess (max 2/round, pauses at 5/6) */
    CHECK(sh_match_rules_set_band(rt, 1, "band_chiave"), "set band_chiave");
    int32_t sir_bi = sh_rules_find_bond(cat, "siracusaShip");
    mcat.chess[7].bonds[0] = (uint8_t)sir_bi;
    int32_t ch_before = count_hand_kind(&ms.players[1], SH_PIECE_CHESS);
    ShRuleEvent ref_ev = { .round = 3 };
    for (int32_t r = 0; r < 18; r++) sh_match_rules_dispatch(rt, 1, SH_RHOOK_REFRESH, &ref_ev);
    CHECK(count_hand_kind(&ms.players[1], SH_PIECE_CHESS) == ch_before + 2, "chiave capped at 2 grants/round");
    CHECK(sh_rules_counter_get(rt, 1, "band:chiave:refreshes") % 6 == 5, "chiave stops progress at 5/6 once cap hit");

    /* 余: R8 with exactly 1 active bond -> +36 layers */
    CHECK(sh_match_rules_set_band(rt, 0, "band_yu"), "set band_yu");
    int32_t yan_bi = sh_rules_find_bond(cat, "yanShip");
    rt->seats[0].bond_active_mask = (UINT32_C(1) << (unsigned)yan_bi);
    rt->seats[0].layers[yan_bi] = 10;
    ms.round = 8;
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_ROUND_START, &ref_ev);
    CHECK(rt->seats[0].layers[yan_bi] == 46, "yu R8 single active bond +36 layers");

    /* 凯瑟琳: level-up offers 3 items from pool_equip_kathe */
    CHECK(sh_match_rules_set_band(rt, 2, "band_cathy"), "set band_cathy");
    int32_t off_before = rt->seats[2].offer_count;
    ShRuleEvent lv_ev = { .round = 8, .level = 5 };
    sh_match_rules_dispatch(rt, 2, SH_RHOOK_LEVEL_UP, &lv_ev);
    CHECK(rt->seats[2].offer_count == off_before + 1 && rt->seats[2].offers[off_before].count == 3, "cathy level-up offered 3 items");

    /* Active Band Command chain (g.bandCmd): unlock-by-round + useCommand + cooldown + replacement draft */
    ShBandRuleDef *b0 = &cat->bands[0];
    b0->skill_count = 2;
    memset(b0->skills, 0, sizeof(b0->skills));
    strcpy(b0->skills[0].effect_id, "cmd_test_lv1");
    strcpy(b0->skills[0].next_effect_id, "cmd_test_lv2");
    strcpy(b0->skills[0].unlock_type, "band_skill_load_by_round");
    strcpy(b0->skills[0].unlock_param_a, "5");
    b0->skills[0].type = SH_BAND_SKILL_ACTIVE;
    b0->skills[0].avail_type = SH_BAND_AVAIL_ROUND_RESET;
    b0->skills[0].avail_count = 1;
    b0->skills[0].cost = 2;
    b0->skills[0].target_type = SH_BAND_TGT_NO_TARGET;
    b0->skills[0].buff_count = 1;
    strcpy(b0->skills[0].buffs[0].key, "skill_gain_gold_cd_by_gold");
    b0->skills[0].buffs[0].bb[0] = (ShRuleBbNum){ "mingold", 4 };
    b0->skills[0].buffs[0].bb[1] = (ShRuleBbNum){ "maxgold", 4 };
    b0->skills[0].buffs[0].bb_count = 2;

    strcpy(b0->skills[1].effect_id, "cmd_test_lv2");
    b0->skills[1].type = SH_BAND_SKILL_ACTIVE;
    b0->skills[1].avail_type = SH_BAND_AVAIL_COOLDOWN;
    b0->skills[1].avail_count = 2;
    b0->skills[1].cost = 1;
    b0->skills[1].target_type = SH_BAND_TGT_NO_TARGET;
    b0->skills[1].buff_count = 1;
    strcpy(b0->skills[1].buffs[0].key, "skill_gain_gold_cd_by_gold");
    b0->skills[1].buffs[0].bb[0] = (ShRuleBbNum){ "mingold", 6 };
    b0->skills[1].buffs[0].bb[1] = (ShRuleBbNum){ "maxgold", 6 };
    b0->skills[1].buffs[0].bb_count = 2;

    /* Give band[1] an active command too so skill_change_1 draft has a candidate */
    ShBandRuleDef *b1 = &cat->bands[1];
    b1->skill_count = 1;
    memset(&b1->skills[0], 0, sizeof(b1->skills[0]));
    strcpy(b1->skills[0].effect_id, "cmd_alt_1");
    b1->skills[0].type = SH_BAND_SKILL_ACTIVE;
    b1->skills[0].avail_type = SH_BAND_AVAIL_ROUND_RESET;
    b1->skills[0].avail_count = 1;
    b1->skills[0].cost = 0;

    ms.round = 3;
    CHECK(sh_match_rules_set_band(rt, 0, b0->band_id), "set command-enabled band");
    CHECK(strcmp(rt->seats[0].command.current_effect_id, "cmd_test_lv1") == 0, "starts on lv1 command before R5");
    ms.round = 5;
    sh_band_begin_command_prep(rt, 0);
    CHECK(strcmp(rt->seats[0].command.current_effect_id, "cmd_test_lv2") == 0, "upgraded to lv2 command at R5");
    ShBandCommandTarget tgts[4];
    CHECK(sh_band_command_targets(rt, 0, tgts, 4) == 1, "NO_TARGET returns 1 target");
    ms.players[0].gold = 5;
    CHECK(sh_band_use_command(rt, 0, "cmd_test_lv2", &tgts[0]) == SH_MATCH_OK, "use active band command");
    CHECK(ms.players[0].gold == 10, "spent 1 gold and gained 6 gold");
    CHECK(sh_band_use_command(rt, 0, "cmd_test_lv2", &tgts[0]) == SH_MATCH_ERR_BAD_TARGET, "command blocked while on cooldown");
    CHECK(sh_band_open_skill_change_draft(rt, 0, "skill_change_1"), "open command replacement draft");
    CHECK(sh_band_pick_command_draft(rt, 0, rt->seats[0].command.drafts[0].id, 0) == SH_MATCH_OK, "pick swapped command");
    CHECK(rt->seats[0].command.swapped && strcmp(rt->seats[0].command.current_effect_id, "cmd_alt_1") == 0, "command swapped");

    sh_match_rules_runtime_destroy(rt);
    sh_match_rules_catalog_destroy(cat);
    return 0;
}

/* =========================================================================
 * Test 3: Items, Consumables, Progress Counters, 变形同构体 & Bond Recomputation
 * ========================================================================= */
static int test_items_emblems_and_progress(void) {
    ShMatchRulesCatalog *cat = sh_match_rules_catalog_create_default();
    ShMatchCatalog mcat;
    ShMatchState ms;
    setup_basic_match(&mcat, &ms, 4, 300u);
    ShMatchRulesRuntime *rt = sh_match_rules_runtime_create(cat, &ms, 300u, "mode_multi_normal", "act1autochess_m01");

    int32_t yan_bi = sh_rules_find_bond(cat, "yanShip");
    mcat.chess[0].bonds[0] = (uint8_t)yan_bi;
    ShMatchUnit *u0 = place_board_chess(&ms, 0, 0, 9, 2, SH_DIR_RIGHT, 1);
    ShRuleEvent ev = {0};

    /* 盟约之币: destroy -> +1 gold */
    int32_t g0 = ms.players[0].gold;
    CHECK(sh_item_meta_on_equip(rt, 0, "chess_item_1_03_e_a", 500, u0->uid, &ev) == SH_MATCH_OK, "equip 盟约之币");
    CHECK(!ev.keep_item && ms.players[0].gold == g0 + 1, "盟约之币 consumed & granted +1 gold");

    /* 随身身份牌: destroy -> +3 bond layers (unactivated) */
    CHECK(sh_item_meta_on_equip(rt, 0, "chess_item_1_04_e_a", 501, u0->uid, &ev) == SH_MATCH_OK, "equip 随身身份牌");
    CHECK(!ev.keep_item && rt->seats[0].layers[yan_bi] == 3, "随身身份牌 +3 yanShip layers");

    /* 人事部文档: destroy -> deploy_cap >= 9 */
    CHECK(sh_item_meta_on_equip(rt, 0, "chess_item_4_02_e_a", 502, u0->uid, &ev) == SH_MATCH_OK, "equip 人事部文档");
    CHECK(ms.players[0].deploy_cap == 9, "deploy cap raised to 9");

    /* 见钱眼开玩偶 + 精打细算玩偶 -> round start gold */
    CHECK(sh_item_meta_on_equip(rt, 0, "chess_item_4_03_e_a", 503, u0->uid, &ev) == SH_MATCH_OK, "equip 见钱眼开玩偶");
    CHECK(sh_item_meta_on_equip(rt, 0, "chess_item_4_04_e_a", 504, u0->uid, &ev) == SH_MATCH_OK, "equip 精打细算玩偶");
    g0 = ms.players[0].gold;
    ms.round = 2;
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_ROUND_START, &ev);
    CHECK(ms.players[0].gold == g0 + 4, "pending +3 (见钱眼开) + recurring +1 (精打细算)");

    /* 博士投影 normal -> stays equipped, promotes at round start; golden refuses already-elite */
    CHECK(sh_item_meta_on_equip(rt, 0, "chess_item_5_06_e_a", 505, u0->uid, &ev) == SH_MATCH_OK, "equip 博士投影 normal");
    CHECK(ev.keep_item && u0->star == 1, "博士投影 normal stays equipped until round start");
    ms.round = 3;
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_ROUND_START, &ev);
    CHECK(u0->star == 2, "博士投影 normal promoted holder at round start");
    CHECK(sh_item_meta_on_equip(rt, 0, "chess_item_5_06_e_b", 506, u0->uid, &ev) == SH_MATCH_ERR_BAD_TARGET, "博士投影 refuses already-elite");

    /* 商业包装方案: progress counter tracks sells 0/8 -> 7/8 -> wraps to 0/8 & grants chess */
    ShMatchUnit *u1 = place_board_chess(&ms, 0, 0, 9, 3, SH_DIR_RIGHT, 1);
    CHECK(sh_item_meta_on_equip(rt, 0, "chess_item_5_07_e_a", 507, u1->uid, &ev) == SH_MATCH_OK, "equip 商业包装方案");
    CHECK(ev.keep_item, "商业包装方案 stays equipped");
    uint32_t pseudo_uid = (u1->uid << 4) | 0u;
    int32_t h_before = count_hand_kind(&ms.players[0], SH_PIECE_CHESS);
    ShRuleEvent sold_ev = { .round = 3, .kind = SH_PIECE_CHESS, .def_idx = 0 };
    for (int32_t k = 0; k < 7; k++) sh_match_rules_dispatch(rt, 0, SH_RHOOK_SOLD, &sold_ev);
    ShItemProgress prog = sh_item_get_progress(rt, 0, "chess_item_5_07_e_a", pseudo_uid);
    CHECK(prog.has_progress && prog.current == 7 && prog.total == 8, "商业包装方案 progress == 7/8");
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_SOLD, &sold_ev);
    prog = sh_item_get_progress(rt, 0, "chess_item_5_07_e_a", pseudo_uid);
    CHECK(prog.current == 0 && count_hand_kind(&ms.players[0], SH_PIECE_CHESS) == h_before + 1, "8th sell grants chess & resets progress");

    /* 突变细胞: after battle destroys holder, returns cell to hand, grants tier+1 chess */
    ShMatchUnit *u_mut = place_board_chess(&ms, 0, 1, 9, 4, SH_DIR_RIGHT, 1);
    CHECK(sh_item_meta_on_equip(rt, 0, "chess_item_5_08_e_a", 508, u_mut->uid, &ev) == SH_MATCH_OK, "equip 突变细胞");
    int32_t it_before = count_hand_kind(&ms.players[0], SH_PIECE_ITEM);
    int32_t ch_before = count_hand_kind(&ms.players[0], SH_PIECE_CHESS);
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_BATTLE_RESULT, &ev);
    CHECK(!u_mut->active, "突变细胞 destroyed holder after battle");
    CHECK(count_hand_kind(&ms.players[0], SH_PIECE_ITEM) == it_before + 1, "突变细胞 returned to hand");
    CHECK(count_hand_kind(&ms.players[0], SH_PIECE_CHESS) == ch_before + 1, "突变细胞 granted tier+1 operator");

    /* 天师古鼎 + 炎国短刀 on yanShip holder -> +2 gold per chess gain, max 3/round */
    ShMatchUnit *u_yan = place_board_chess(&ms, 0, 0, 9, 5, SH_DIR_RIGHT, 1);
    CHECK(sh_item_meta_on_equip(rt, 0, "chess_item_3_04_e_a", 509, u_yan->uid, &ev) == SH_MATCH_OK, "equip 炎国短刀");
    CHECK(sh_item_meta_on_equip(rt, 0, "chess_item_6_03_e_a", 510, u_yan->uid, &ev) == SH_MATCH_OK, "equip 天师古鼎");
    int32_t g_caul = ms.players[0].gold;
    ShRuleEvent gain_ev = { .round = 3, .kind = SH_PIECE_CHESS, .def_idx = 0 };
    for (int32_t k = 0; k < 5; k++) sh_match_rules_dispatch(rt, 0, SH_RHOOK_GAIN, &gain_ev);
    CHECK(ms.players[0].gold == g_caul + 6, "天师古鼎 paid 2x3=6 gold and respected max 3/round cap");

    /* 变形同构体 + 不屈弹射器 -> grants indomShip bond */
    const char *morph_pair[2] = { "chess_item_6_09_e_a", "chess_item_2_01_e_a" };
    int32_t g_bonds[4];
    int32_t gn = sh_item_morph_granted_bonds(cat, morph_pair, 2, false, g_bonds, 4);
    int32_t indom_bi = sh_rules_find_bond(cat, "indomShip");
    CHECK(gn == 1 && g_bonds[0] == indom_bi, "变形同构体 + 不屈弹射器 grants indomShip");

    /* 调和 (maniShip) +1 core bond & 独行 (soloShip) downward bond */
    int32_t harm_bi = sh_rules_find_bond(cat, "maniShip");
    int32_t solo_bi = sh_rules_find_bond(cat, "soloShip");
    mcat.chess[8].bonds[0] = (uint8_t)harm_bi;
    mcat.chess[9].bonds[0] = (uint8_t)harm_bi;
    mcat.chess[10].bonds[0] = (uint8_t)yan_bi;
    mcat.chess[11].bonds[0] = (uint8_t)solo_bi;
    /* Seat 1: 2 maniShip + 2 distinct yanShip -> yanShip gets +1 harmony = 3 (active!) */
    place_board_chess(&ms, 1, 8, 9, 2, SH_DIR_RIGHT, 1);
    place_board_chess(&ms, 1, 9, 9, 3, SH_DIR_RIGHT, 1);
    place_board_chess(&ms, 1, 0, 9, 4, SH_DIR_RIGHT, 1);
    place_board_chess(&ms, 1, 10, 9, 5, SH_DIR_RIGHT, 1);
    place_board_chess(&ms, 1, 11, 9, 6, SH_DIR_RIGHT, 1);
    sh_bonds_recompute_ext(rt, 1);
    CHECK((rt->seats[1].bond_active_mask & (UINT32_C(1) << (unsigned)harm_bi)) != 0, "maniShip active");
    CHECK((rt->seats[1].bond_harmony_mask & (UINT32_C(1) << (unsigned)yan_bi)) != 0, "yanShip got harmony +1");
    CHECK(rt->seats[1].bond_counts[yan_bi] == 3 && (rt->seats[1].bond_active_mask & (UINT32_C(1) << (unsigned)yan_bi)) != 0, "yanShip activated via 调和");
    CHECK((rt->seats[1].bond_active_mask & (UINT32_C(1) << (unsigned)solo_bi)) != 0, "soloShip active with 1 member");

    /* 信标 gift survives sender elimination! */
    ShMatchUnit *u_bcn = place_board_chess(&ms, 2, 0, 9, 2, SH_DIR_RIGHT, 2);
    CHECK(sh_item_meta_on_equip(rt, 2, "chess_item_5_04_e_a", 520, u_bcn->uid, &ev) == SH_MATCH_OK, "equip 信标");
    CHECK(!u_bcn->active, "信标 destroyed carrier");
    int32_t gift_target = -1;
    for (int32_t i = 0; i < rt->seats[2].effect_count; i++) {
        if (strcmp(rt->seats[2].effects[i].key, "effect:builtin_gift") == 0) {
            gift_target = rt->seats[2].effects[i].target_seat;
        }
    }
    CHECK(gift_target >= 0, "信标 scheduled builtin_gift");
    ms.players[2].eliminated = 1;
    int32_t t_before = count_hand_kind(&ms.players[gift_target], SH_PIECE_CHESS);
    sh_match_rules_dispatch_eliminated(rt, 2, SH_RHOOK_ROUND_START);
    CHECK(count_hand_kind(&ms.players[gift_target], SH_PIECE_CHESS) == t_before + 1, "信标 gift delivered after sender elimination");

    /* 画卷 Art & 神秘顾客 destroy */
    int32_t h1_c = count_hand_kind(&ms.players[1], SH_PIECE_CHESS);
    CHECK(sh_item_meta_on_art(rt, 1, "chess_item_6_02_m", 530, ms.players[1].board[0].uid, &ev) == SH_MATCH_OK, "画卷 Art copy");
    CHECK(count_hand_kind(&ms.players[1], SH_PIECE_CHESS) == h1_c + 1, "画卷 copied target operator");
    int32_t g1 = ms.players[1].gold;
    int32_t h3_i = count_hand_kind(&ms.players[3], SH_PIECE_ITEM);
    CHECK(sh_item_meta_on_destroy(rt, 1, "chess_item_6_01_m", 531, true) == SH_MATCH_OK, "神秘顾客 active destroy");
    CHECK(ms.players[1].gold == g1 + 1 && count_hand_kind(&ms.players[3], SH_PIECE_ITEM) == h3_i + 1,
          "神秘顾客 paid +1 gold and passed to next alive seat (skipping eliminated seat 2)");

    sh_match_rules_runtime_destroy(rt);
    sh_match_rules_catalog_destroy(cat);
    return 0;
}

/* =========================================================================
 * Test 4: Garrisons (投资人 x2/x3, onPrice ordering, 拉普兰德, 铃兰) & Add-on Bonds
 * ========================================================================= */
static int test_garrisons_and_addon_bonds(void) {
    ShMatchRulesCatalog *cat = sh_match_rules_catalog_create_default();
    ShMatchCatalog mcat;
    ShMatchState ms;
    setup_basic_match(&mcat, &ms, 2, 400u);
    ShMatchRulesRuntime *rt = sh_match_rules_runtime_create(cat, &ms, 400u, "mode_multi_normal", "act1autochess_m01");

    /* Bind match chess 0 -> chess_char_3_01_a (lateranoShip, garrison_25_a: SERVER_ADD_BOND_CHESS_ALL +2) */
    sh_match_rules_bind_chess(rt, 0, "chess_char_3_01_a");
    int32_t lat_bi = sh_rules_find_bond(cat, "lateranoShip");
    int32_t inv_bi = sh_rules_find_bond(cat, "investShip");
    int32_t vis_bi = sh_rules_find_bond(cat, "visiShip");

    /* Normal SERVER_GAIN -> +2 layers */
    ShMatchUnit *u = place_board_chess(&ms, 0, 0, 9, 3, SH_DIR_RIGHT, 1);
    ShRuleEvent gev = { .round = 1, .kind = SH_PIECE_CHESS, .piece_uid = u->uid, .def_idx = 0 };
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_GAIN, &gev);
    CHECK(rt->seats[0].layers[lat_bi] == 2, "garrison_25_a added +2 layers");

    /* 投资人 active (<100 layers) -> x2 repeat (+4 layers) */
    rt->seats[0].bond_active_mask |= (UINT32_C(1) << (unsigned)inv_bi);
    CHECK(sh_garrison_invest_repeat(rt, 0) == 2, "investShip repeat == 2");
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_GAIN, &gev);
    CHECK(rt->seats[0].layers[lat_bi] == 6, "investShip x2 repeated SERVER_GAIN (+4)");

    /* 投资人 >= 100 layers -> x3 repeat (+6 layers) */
    rt->seats[0].layers[inv_bi] = 100;
    CHECK(sh_garrison_invest_repeat(rt, 0) == 3, "investShip >=100 repeat == 3");
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_GAIN, &gev);
    CHECK(rt->seats[0].layers[lat_bi] == 12, "investShip x3 repeated SERVER_GAIN (+6)");

    /* onPrice ordering: SERVER_CHESS_PRICE (-1) runs BEFORE 远见 visiShip 150-layer (-1) -> 2 -> 0 */
    int32_t ci0 = sh_rules_find_chess(cat, "chess_char_3_01_a");
    strcpy(cat->chess[ci0].garrison_ids[cat->chess[ci0].garrison_count++], "garrison_04_a");
    rt->seats[0].bond_active_mask |= (UINT32_C(1) << (unsigned)vis_bi);
    int32_t g_before = ms.players[0].gold;
    sh_rules_add_layers(rt, 0, "visiShip", 150, true);
    CHECK(ms.players[0].gold == g_before + 15, "visiShip 150 layers paid 3x5=15 gold milestones");
    ShRuleEvent pev = { .round = 1, .kind = SH_PIECE_CHESS, .def_idx = 0, .price = 2 };
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_PRICE, &pev);
    CHECK(pev.price == 0, "SERVER_CHESS_PRICE (-1) + visiShip 150-layer (-1) -> price 0");

    /* 铃兰 SERVER_TRIGGER_ANOTHER (scope: front) triggers front unit's SERVER_GAIN */
    int32_t ci1 = sh_rules_find_chess(cat, "chess_char_1_15_a");
    strcpy(cat->chess[ci1].garrison_ids[0], "garrison_60_a");
    cat->chess[ci1].garrison_count = 1;
    sh_match_rules_bind_chess(rt, 1, "chess_char_1_15_a");
    place_board_chess(&ms, 0, 1, 9, 2, SH_DIR_RIGHT, 1); /* facing RIGHT toward u at (9,3) */
    int32_t l_before = rt->seats[0].layers[lat_bi];
    ShRuleEvent psev = { .round = 2 };
    sh_match_rules_dispatch(rt, 0, SH_RHOOK_PREP_START, &psev);
    CHECK(rt->seats[0].layers[lat_bi] == l_before + 6, "铃兰 front trigger re-ran front unit's SERVER_GAIN x3");

    sh_match_rules_runtime_destroy(rt);
    sh_match_rules_catalog_destroy(cat);
    return 0;
}

/* =========================================================================
 * Test 5: 联防 (ShUniteField), 最终攻势 / 隐藏 Boss & HMAC Match Secret
 * ========================================================================= */
static int test_unite_hidden_core_and_secret(void) {
    ShMatchRulesCatalog *cat = sh_match_rules_catalog_create_default();
    ShMatchCatalog mcat;
    ShMatchState ms;
    setup_basic_match(&mcat, &ms, 4, 500u);
    ShMatchRulesRuntime *rt = sh_match_rules_runtime_create(cat, &ms, 500u, "mode_multi_hard", "act1autochess_m01");

    int32_t yan_bi = sh_rules_find_bond(cat, "yanShip");
    /* Seat 0 & 1 are perfect helpers (both 2 units, active yanShip, seat 1 has MORE layers -> seat 1 goes RIGHT +8!) */
    ShMatchUnit *s0u0 = place_board_chess(&ms, 0, 0, 9, 2, SH_DIR_RIGHT, 1);
    ShMatchUnit *s0u1 = place_board_chess(&ms, 0, 1, 10, 4, SH_DIR_RIGHT, 1);
    ShMatchUnit *s1u0 = place_board_chess(&ms, 1, 0, 9, 3, SH_DIR_RIGHT, 2);
    ShMatchUnit *s1u1 = place_board_chess(&ms, 1, 1, 11, 5, SH_DIR_RIGHT, 1);
    rt->seats[0].bond_active_mask = (UINT32_C(1) << (unsigned)yan_bi);
    rt->seats[0].layers[yan_bi] = 20;
    rt->seats[1].bond_active_mask = (UINT32_C(1) << (unsigned)yan_bi);
    rt->seats[1].layers[yan_bi] = 50;

    ShUniteNormalResult nres[4];
    memset(nres, 0, sizeof(nres));
    nres[0].seat = 0; nres[0].perfect = true;
    nres[0].units_end_count = 2;
    nres[0].units_end[0] = (ShUniteUnitEndState){ .uid = s0u0->uid, .alive = true, .hp_pct = 0.75, .sp = 12.0 };
    nres[0].units_end[1] = (ShUniteUnitEndState){ .uid = s0u1->uid, .alive = false, .hp_pct = 0.0, .sp = 0.0 };
    nres[0].pending_layer_gains[yan_bi] = 5;

    nres[1].seat = 1; nres[1].perfect = true;
    nres[1].units_end_count = 2;
    nres[1].units_end[0] = (ShUniteUnitEndState){ .uid = s1u0->uid, .alive = true, .hp_pct = 1.0, .sp = 30.0 };
    nres[1].units_end[1] = (ShUniteUnitEndState){ .uid = s1u1->uid, .alive = true, .hp_pct = 0.5, .sp = 5.0 };

    nres[2].seat = 2; nres[2].perfect = false; nres[2].leaked_count = 2;
    nres[2].leaked[0] = (ShUniteLeakRecord){ .enemy_key = "enemy_1007_slime", .source_seat = 2, .lpr = 1, .counted = true, .bounty_coins = 2, .bounty_owner_seat = 2 };
    nres[2].leaked[1] = (ShUniteLeakRecord){ .enemy_key = "enemy_1020_sarkaz", .source_seat = 2, .lpr = 1, .counted = true };

    nres[3].seat = 3; nres[3].perfect = false; nres[3].leaked_count = 1;
    nres[3].leaked[0] = (ShUniteLeakRecord){ .enemy_key = "enemy_1000_gopro", .source_seat = 3, .lpr = 1, .counted = true };

    ShUnitePlan plan;
    CHECK(sh_unite_plan(rt, nres, 4, &plan), "unite triggered");
    CHECK(plan.helper_count == 2, "2 helpers selected");
    CHECK(plan.helper_seats[0] == 1 && plan.helper_seats[1] == 0, "seat 1 (higher layers) ranked first for right half");
    CHECK(plan.leaked_count == 3, "3 leaked enemies pooled");

    ShUniteField field;
    CHECK(sh_unite_compose_field(rt, &plan, nres, 4, 60.0, &field), "unite field composed");
    CHECK(strcmp(field.wave_template_id, "act1autochess_escaped_multi") == 0, "2 helpers use escaped_multi");
    CHECK(field.helper_col_offset[0] == 8 && field.helper_col_offset[1] == 0, "right helper +8, left helper +0");
    CHECK(!field.layer_gains_enabled, "unite disables IN_BATTLE layer gains");
    CHECK(field.helper_layers[1][yan_bi] == 25, "seat 0 reached layers = 20 + 5 pending");
    CHECK(field.unit_count == 4, "4 total units merged onto shared field");
    /* Verify geometry shift & carry state */
    bool found_right_shifted = false, found_down_carry = false;
    for (int32_t i = 0; i < field.unit_count; i++) {
        if (field.units[i].uid == s1u0->uid) {
            CHECK(field.units[i].field_c == s1u0->c + 8 && fabs(field.units[i].carry.sp - 30.0) < 1e-9, "right unit shifted +8 with SP carried");
            found_right_shifted = true;
        }
        if (field.units[i].uid == s0u1->uid) {
            CHECK(field.units[i].field_c == s0u1->c && field.units[i].carry.down, "downed unit enters forced-exit carryState");
            found_down_carry = true;
        }
    }
    CHECK(found_right_shifted && found_down_carry, "unite carry states & offsets verified");

    /* Leak accounting: ignore unite_runtime split child, bill real leak + unspawned, credit bounty gold */
    ShUniteLeakRecord u_leaked[2] = {
        { .enemy_key = "enemy_1020_sarkaz", .source_seat = 2, .counted = true, .unite_runtime = false },
        { .enemy_key = "enemy_split_child", .source_seat = 2, .counted = true, .unite_runtime = true }
    };
    ShUniteLeakRecord u_unspawned[1] = {
        { .enemy_key = "enemy_1000_gopro", .source_seat = 3, .counted = true }
    };
    int32_t killers[1] = { 1 }, bcoins[1] = { 2 };
    ShUniteSettlement settle;
    sh_unite_account_survivors(&plan, u_leaked, 2, u_unspawned, 1, killers, 1, bcoins, 10, &settle);
    CHECK(settle.lp_loss[2] == 1 && settle.lp_loss[3] == 1 && settle.lp_loss[0] == 0, "unite_runtime child not billed");
    CHECK(settle.bounty_gold[1] == 2 && !settle.all_stopped, "helper 1 received kill bounty gold");

    /* Boss field geometry */
    ShBossPlacement pL = sh_boss_field_placement('L', 9, 2, SH_DIR_RIGHT);
    ShBossPlacement pR = sh_boss_field_placement('R', 10, 3, SH_DIR_RIGHT);
    ShBossPlacement pRu = sh_boss_field_placement('R', 10, 3, SH_DIR_UP);
    CHECK(pL.row == 2 && pL.col == 2 && pL.dir == SH_DIR_RIGHT, "boss left placement exact");
    CHECK(pR.row == 3 && pR.col == 17 && pR.dir == SH_DIR_LEFT, "boss right placement mirrors col & RIGHT->LEFT");
    CHECK(pRu.dir == SH_DIR_UP, "boss right placement preserves UP");

    /* Boss pairing (4 -> 2 pairs, then seat 3 leaves -> intact pair preserved + 1 solo) */
    int32_t alive4[4] = { 0, 1, 2, 3 };
    ShRng prng; sh_rng_init(&prng, 777u);
    ShBossPair pairs4[4];
    int32_t np4 = sh_boss_pair_players(alive4, 4, NULL, 0, &prng, pairs4, 4);
    CHECK(np4 == 2 && pairs4[0].count == 2 && pairs4[1].count == 2, "4 players -> 2 pairs");
    int32_t alive3[3] = { pairs4[0].seats[0], pairs4[0].seats[1], pairs4[1].seats[0] };
    ShBossPair pairs3[4];
    int32_t np3 = sh_boss_pair_players(alive3, 3, pairs4, np4, &prng, pairs3, 4);
    CHECK(np3 == 2 && pairs3[0].count == 2 && pairs3[1].count == 1, "intact pair preserved + 1 odd solo");

    /* Boss HP scaling */
    CHECK(fabs(sh_boss_pool_hp(cat, "boss_1", 2, true,  1, false, 1.0) - 1800000.0) < 1e-6, "boss_1 HARD solo = 1.8M");
    CHECK(fabs(sh_boss_pool_hp(cat, "boss_1", 2, false, 4, false, 1.0) - 7200000.0) < 1e-6, "boss_1 HARD 4p = 7.2M");
    CHECK(fabs(sh_boss_pool_hp(cat, "boss_1", 2, false, 6, true,  1.0) - 10800000.0) < 1e-6, "boss_1 HARD exp 6p = 10.8M");
    CHECK(fabs(sh_boss_pool_hp(cat, "boss_8", 3, false, 4, false, 1.0) - 28800000.0) < 1e-6, "boss_8 ABYSS 4p = 28.8M");

    /* SharedBossPool float-dust-free damage + BOSS_HIT 20/50/80% steps + CreditPool */
    ShSharedBossPool bp;
    sh_boss_pool_init(&bp, 1000.0);
    uint8_t steps = 0;
    sh_boss_pool_damage(&bp, 0, 250.0, &steps);
    CHECK(steps == 0x01u, "25% triggered 20% step bit only");
    sh_boss_pool_damage(&bp, 0, 300.0, &steps);
    CHECK(steps == 0x02u, "55% triggered 50% step bit only");
    ShCreditPool cp = { .pool = &bp, .acked = 100.0, .cum = 0.0 };
    CHECK(fabs(sh_credit_pool_damage(&cp, 1, 80.0, &steps)) < 1e-9, "CreditPool <= acked credits 0");
    CHECK(fabs(sh_credit_pool_damage(&cp, 1, 50.0, &steps) - 30.0) < 1e-9, "CreditPool beyond acked credits 30");
    /* Remaining HP = 420.0; hit for 419.5 leaves 0.5 < 1.0 -> must take full 420.0 leaving exact 0.0! */
    double kill_dealt = sh_boss_pool_damage(&bp, -1, 419.5, &steps);
    CHECK(fabs(kill_dealt - 420.0) < 1e-12 && bp.hp == 0.0, "float-dust-free kill leaves exact 0.0 HP");
    CHECK(fabs(bp.unowned - 420.0) < 1e-9, "unowned damage tracked separately");

    /* Hidden Core eligibility & progression */
    ShHiddenCore hc;
    sh_hidden_core_init(&hc, cat, 2, false, false, true, "boss_1", "boss_8");
    CHECK(fabs(hc.overtime_after_sec - 150.0) < 1e-9, "AI teammate overtime grace = 150s");
    CHECK(!sh_hidden_core_check_eligible(&hc, 1200, 10, 4), "layer_sum == 1200 not strictly > 1200");
    CHECK(!sh_hidden_core_check_eligible(&hc, 1201, 1, 4), "team_lp == 1 fails minTeamLpExclusive");
    CHECK(sh_hidden_core_check_eligible(&hc, 1201, 2, 4), "layer_sum > 1200 && team_lp > 1 eligible");

    rt->seats[0].layers[yan_bi] = 700;
    rt->seats[1].layers[yan_bi] = 600;
    sh_hidden_core_begin_final_assault(&hc, rt);
    CHECK(hc.frozen_layer_sum == 1300 && hc.team_lp > 2, "Final Assault froze 1300 active layers");
    CHECK(sh_hidden_core_on_final_assault_win(&hc, rt), "Hidden Core unlocked after Final Assault win");
    CHECK(hc.unlocked && hc.hidden_active && hc.pool.max_hp > 10000000.0, "Hidden Core boss_8 pool initialized");
    CHECK(hc.pool.hit_steps_emitted[0] == 0, "BOSS_HIT steps reset for Hidden Core");

    /* HMAC-SHA256 Match Secret (bit-exact parity with server/match/secret.js) */
    ShMatchSecret sec1, sec2;
    sh_secret_from_seed(12345u, &sec1);
    sh_secret_from_seed(12345u, &sec2);
    CHECK(strlen(sec1.hex) == 64 && strcmp(sec1.hex, sec2.hex) == 0, "seedSecret deterministic 64-hex");
    CHECK(strcmp(sec1.hex, "5b26e0198803cdb71687e667f119849ba4fd8ff8e3aa4f0bcd92dab99145591f") == 0,
          "seedSecret bit-exact SHA-256 parity");
    uint32_t s_a = sh_secret_stream_seed(&sec1, "draft");
    uint32_t s_b = sh_secret_stream_seed(&sec1, "meta");
    CHECK(s_a == UINT32_C(2171563695) && s_b == UINT32_C(3552828467),
          "secretSeed bit-exact HMAC-SHA256 parity");
    CHECK(s_a != s_b && s_a == sh_secret_stream_seed(&sec2, "draft"), "secretSeed deterministic & salt-isolated");
    char tag[16];
    size_t tlen = sh_secret_tag(&sec1, "match", tag, sizeof(tag));
    CHECK(tlen > 0 && tlen <= 10 && strcmp(tag, "1264md0e9f") == 0, "secretTag bit-exact base36 parity");

    sh_match_rules_runtime_destroy(rt);
    sh_match_rules_catalog_destroy(cat);
    return 0;
}

/* =========================================================================
 * Test 6: 自选 DIY (ShDiyLoadout) & 补位 (ShStandInResolver)
 * ========================================================================= */
static int test_diy_and_standin(void) {
    ShMatchRulesCatalog *cat = sh_match_rules_catalog_create_default();

    /* Module exclusion rule */
    CHECK(sh_diy_is_module_allowed("PHY-X"), "normal module allowed");
    CHECK(!sh_diy_is_module_allowed("ISW-A"), "ISW-A rejected");
    CHECK(!sh_diy_is_module_allowed("SO-A") && !sh_diy_is_module_allowed("SO-B"), "SO-* rejected");
    CHECK(!sh_diy_is_module_allowed("RA-A"), "RA-A rejected");

    /* Prototype locked selection check */
    ShDiyPick proto_ok = { .slot_key = "chess_char_5_diy1_a", .char_id = "char_603_csnipe", .skill_index = -1, .uni_equip_id = "" };
    ShDiyPick norm;
    char err[128];
    CHECK(sh_diy_check_pick(cat, "chess_char_5_diy1_a", &proto_ok, &norm, err, sizeof(err)), "prototype pick accepted");
    CHECK(norm.skill_index == 2, "prototype auto-filled locked skillIndex == 2");

    ShDiyPick proto_bad = { .slot_key = "chess_char_5_diy1_a", .char_id = "char_603_csnipe", .skill_index = 0, .uni_equip_id = "" };
    CHECK(!sh_diy_check_pick(cat, "chess_char_5_diy1_a", &proto_bad, NULL, err, sizeof(err)), "prototype wrong skill rejected");

    /* Owned operator pick + elite module attr delta composition */
    ShDiyPick owned_ok = { .slot_key = "chess_char_5_diy2_a", .char_id = "char_003_kalts", .skill_index = 2, .uni_equip_id = "uniequip_002_kalts" };
    ShResolvedUnitRecord rec;
    CHECK(sh_diy_compose_record(cat, "chess_char_5_diy2_a", &owned_ok, true, &rec), "DIY elite composed");
    CHECK(rec.valid && rec.is_diy && !rec.is_diy_proto && rec.is_golden, "DIY elite flags");
    CHECK(strcmp(rec.diy_for, "chess_char_5_diy2_a") == 0, "diy_for set to slot baseId");
    CHECK(strcmp(rec.char_id, "char_003_kalts") == 0 && rec.skill_index == 2, "charId & skillIndex exact");
    CHECK(rec.module_active && strcmp(rec.uni_equip_id, "uniequip_002_kalts") == 0, "elite module active");
    CHECK(fabs(rec.stats.max_hp - 2220.0) < 1e-6 && fabs(rec.stats.atk - 565.0) < 1e-6, "elite stats include module attr delta");
    CHECK(rec.garrison_count == 0, "DIY never carries garrisons");
    CHECK(rec.bond_count == 1 && strcmp(rec.bond_ids[0], "emptyShip") == 0, "DIY derives operator bonds");

    /* Loadout validation: ISW-A module rejected; duplicate owned rejected */
    ShDiyLoadout bad_mod = { .pick_count = 1, .collab_enabled = false };
    bad_mod.picks[0] = (ShDiyPick){ .slot_key = "chess_char_5_diy2_a", .char_id = "char_003_kalts", .skill_index = 2, .uni_equip_id = "uniequip_isw_kalts" };
    CHECK(!sh_diy_validate_loadout(cat, &bad_mod, NULL, err, sizeof(err)), "ISW-A module rejected by validate_loadout");

    ShDiyLoadout good_lo = { .pick_count = 2, .collab_enabled = false };
    good_lo.picks[0] = proto_ok;
    good_lo.picks[1] = owned_ok;
    ShDiyLoadout clean;
    CHECK(sh_diy_validate_loadout(cat, &good_lo, &clean, err, sizeof(err)) && clean.pick_count == 2, "valid DIY loadout accepted");

    /* Bench resolution deprioritizes all-bonds-off operator */
    ShDiyLoadout preset = { .pick_count = 3 };
    preset.picks[0] = (ShDiyPick){ .slot_key = "chess_char_5_diy1_a", .char_id = "char_603_csnipe", .skill_index = 2 };
    preset.picks[1] = (ShDiyPick){ .slot_key = "chess_char_5_diy2_a", .char_id = "char_003_kalts", .skill_index = 2 };
    preset.picks[2] = (ShDiyPick){ .slot_key = "diyBench_5_1",        .char_id = "char_172_svrash", .skill_index = 2 };
    const char *off_bonds[1] = { "emptyShip" };
    ShDiyPick resolved[4];
    int32_t rn = sh_diy_resolve_slots(cat, &preset, off_bonds, 1, resolved, 4);
    CHECK(rn == 2, "resolved 2 tier-5 slots");
    CHECK(strcmp(resolved[0].char_id, "char_603_csnipe") == 0 && strcmp(resolved[1].char_id, "char_172_svrash") == 0,
          "all-bonds-off char_003_kalts replaced by bench candidate char_172_svrash");

    /* Stand-in (补位) */
    CHECK(sh_standin_natural_compare("token_2", "token_10") < 0, "naturalCompare numeric order");
    CHECK(sh_standin_natural_compare("token_01", "token_1") > 0, "naturalCompare leading zero tie-break");
    int32_t ci_norm = sh_rules_find_chess(cat, "chess_char_3_01_a");
    int32_t ci_preset = sh_rules_find_chess(cat, "chess_char_1_15_a");
    CHECK(sh_standin_is_droppable(&cat->chess[ci_norm]), "NORMAL w/ backup is droppable");
    CHECK(!sh_standin_is_droppable(&cat->chess[ci_preset]), "PRESET is not droppable");

    ShStandInResolver sres;
    memset(&sres, 0, sizeof(sres));
    sh_standin_mark_dropped(&sres, "chess_char_3_01_a");
    ShResolvedUnitRecord si_rec;
    CHECK(sh_standin_resolve(cat, &sres, "chess_char_3_01_a", &si_rec), "stand-in resolved");
    CHECK(si_rec.is_stand_in && strcmp(si_rec.char_id, "char_603_csnipe") == 0, "replaced with backup char_603_csnipe");
    CHECK(strcmp(si_rec.stand_in_for, "char_103_angel") == 0, "stand_in_for records original charId");
    CHECK(si_rec.bond_count == 1 && strcmp(si_rec.bond_ids[0], "lateranoShip") == 0, "stand-in inherits chess bonds");
    CHECK(si_rec.garrison_count == 1 && strcmp(si_rec.garrison_ids[0], "garrison_25_a") == 0, "stand-in inherits chess garrisons");
    CHECK(si_rec.skill_index == 2, "stand-in uses locked backup.skillIndex");

    sh_match_rules_catalog_destroy(cat);
    return 0;
}

/* =========================================================================
 * Test 7: Official SP_DATA_DIR Full Catalog Coverage Check
 * ========================================================================= */
static int test_official_data_dir_coverage(const char *data_dir) {
    if (!data_dir || !*data_dir) {
        printf("  [info] SP_DATA_DIR not set; skipping external data directory coverage check.\n");
        return 0;
    }
    ShMatchRulesCatalog *cat = sh_match_rules_catalog_load_dir(data_dir);
    CHECK(cat != NULL, "sh_match_rules_catalog_load_dir succeeded");

    CHECK(cat->band_count == 40, "official bands == 40");
    CHECK(cat->item_count == 115, "official items == 115");
    CHECK(cat->garrison_count == 249, "official garrisons == 249");
    CHECK(cat->bond_count == 23, "official bonds == 23");
    CHECK(cat->boss_count == 10, "official bosses == 10");
    CHECK(cat->chess_count == 282, "official chess == 282");
    CHECK(cat->enemy_count == 249, "official enemies == 249");
    CHECK(cat->sp.bounty_count == 129, "official bounty cards == 129");
    CHECK(cat->sp.tactic_count == 43, "official tactic cards == 43");
    CHECK(cat->sp.pool_count == 16, "official pools == 16");
    CHECK(cat->diy.slot_count == 12, "official DIY slots == 12");
    CHECK(cat->diy.unit_count == 99, "official backup units == 99");

    /* Verify 100% of all 249 official garrisons are supported */
    int32_t gar_supported = 0, gar_server = 0;
    for (int32_t i = 0; i < cat->garrison_count; i++) {
        if (sh_garrison_is_supported(&cat->garrisons[i])) gar_supported++;
        if (cat->garrisons[i].event_type != SH_GAR_EV_IN_BATTLE) gar_server++;
    }
    CHECK(gar_supported == 249, "100% of 249 official garrisons supported");

    /* Verify all 115 official items classify cleanly */
    int32_t item_cats[5] = {0};
    for (int32_t i = 0; i < cat->item_count; i++) {
        item_cats[cat->items[i].category]++;
    }
    CHECK(item_cats[SH_ITEM_CAT_CONSUMABLE] > 0 && item_cats[SH_ITEM_CAT_EQUIP_PASSIVE] > 0 &&
          item_cats[SH_ITEM_CAT_ART_MAGIC] == 3 && item_cats[SH_ITEM_CAT_MORPH_EMBLEM] == 2,
          "all 115 items classified across all 5 categories");

    /* Verify droppable stand-in count matches official 55 */
    int32_t droppable = 0;
    for (int32_t i = 0; i < cat->chess_count; i++) {
        if (sh_standin_is_droppable(&cat->chess[i])) droppable++;
    }
    CHECK(droppable == 55, "official droppable stand-in chess == 55");

    /* Run real SP_DRAFT across official R3, R9, R11 schedules & emit JSON */
    ShMatchCatalog mcat;
    ShMatchState ms;
    setup_basic_match(&mcat, &ms, 4, 9001u);
    ShMatchRulesRuntime *rt = sh_match_rules_runtime_create(cat, &ms, 9001u, "mode_multi_hard", "act1autochess_m01");
    int32_t sp_rounds[3] = { 3, 9, 11 };
    for (int32_t r = 0; r < 3; r++) {
        CHECK(sh_sp_draft_enter(rt, sp_rounds[r], false, false, true), "official SP_DRAFT opened");
        CHECK(rt->sp.card_count == 6, "official 4p SP_DRAFT drew 6 cards");
        char jbuf[16384];
        size_t len = sh_match_rules_emit_sp_draft_json(rt, NULL, jbuf, sizeof(jbuf));
        CHECK(len > 150 && len < sizeof(jbuf), "official m.public.sp JSON valid");
        for (int32_t s = 0; s < 4; s++) {
            int32_t turn = sh_sp_draft_turn(&rt->sp);
            int32_t pick = sh_sp_draft_ai_pick(rt, turn);
            CHECK(sh_sp_draft_pick(rt, turn, pick) == SH_MATCH_OK, "official SP_DRAFT pick applied");
        }
        CHECK(rt->sp.done, "official SP_DRAFT finished cleanly");
    }

    /* Resolve real DIY & StandIn on official backups.json */
    ShDiyPick real_diy = { .slot_key = "chess_char_5_diy1_a", .char_id = "char_003_kalts", .skill_index = 2, .uni_equip_id = "" };
    ShResolvedUnitRecord drec;
    CHECK(sh_diy_compose_record(cat, "chess_char_5_diy1_a", &real_diy, false, &drec), "official DIY compose succeeded");
    CHECK(drec.is_diy && strcmp(drec.char_id, "char_003_kalts") == 0 && drec.stats.max_hp > 1000.0, "official DIY stats loaded");

    ShStandInResolver sres;
    memset(&sres, 0, sizeof(sres));
    sh_standin_mark_dropped(&sres, "chess_char_3_01_a");
    ShResolvedUnitRecord srec;
    CHECK(sh_standin_resolve(cat, &sres, "chess_char_3_01_a", &srec), "official stand-in resolved");
    CHECK(srec.is_stand_in && strcmp(srec.char_id, "char_603_csnipe") == 0, "official stand-in matched char_603_csnipe");

    printf("  [official data] bands=%d/40 items=%d/115 garrisons=%d/249 (server=%d, 100%% supported) "
           "bounties=%d/129 tactics=%d/43 pools=%d/16 bosses=%d/10 diy_slots=%d/12 backup_units=%d/99 droppable=%d/55\n",
           cat->band_count, cat->item_count, gar_supported, gar_server,
           cat->sp.bounty_count, cat->sp.tactic_count, cat->sp.pool_count,
           cat->boss_count, cat->diy.slot_count, cat->diy.unit_count, droppable);

    sh_match_rules_runtime_destroy(rt);
    sh_match_rules_catalog_destroy(cat);
    return 0;
}

int main(int argc, char **argv) {
    const char *data_dir = getenv("SP_DATA_DIR");
    if ((!data_dir || !*data_dir) && argc > 1 && argv[1] && *argv[1]) {
        data_dir = argv[1];
    }

    if (test_sp_draft_system() != 0) return 1;
    if (test_all_40_bands_and_commands() != 0) return 1;
    if (test_items_emblems_and_progress() != 0) return 1;
    if (test_garrisons_and_addon_bonds() != 0) return 1;
    if (test_unite_hidden_core_and_secret() != 0) return 1;
    if (test_diy_and_standin() != 0) return 1;
    if (test_official_data_dir_coverage(data_dir) != 0) return 1;

    printf("test_match_rules: ALL %d CHECKS PASSED (0 failures)\n", g_checks);
    return g_failures == 0 ? 0 : 1;
}
