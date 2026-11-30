/* test/c/test_lobby.c — Comprehensive C23 Unit & Invariant Tests for sh_lobby */

#define _POSIX_C_SOURCE 200809L
#include "stronghold/sh_lobby.h"

#include <assert.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_passed = 0;

#define RUN_TEST(fn) do { \
    fn(); \
    g_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

/* =========================================================================
 * Minimal Strict JSON Validator (validates all emitted JSON wire frames)
 * ========================================================================= */

typedef struct JsonCursor {
    const char *p;
} JsonCursor;

static void j_ws(JsonCursor *c) {
    while (*c->p == ' ' || *c->p == '\t' || *c->p == '\n' || *c->p == '\r') c->p++;
}

static bool j_value(JsonCursor *c);

static bool j_string(JsonCursor *c) {
    if (*c->p != '"') return false;
    c->p++;
    while (*c->p && *c->p != '"') {
        if ((unsigned char)*c->p < 0x20u) return false;
        if (*c->p == '\\') {
            c->p++;
            char e = *c->p;
            if (e == '"' || e == '\\' || e == '/' || e == 'b' || e == 'f' ||
                e == 'n' || e == 'r' || e == 't') {
                c->p++;
            } else if (e == 'u') {
                c->p++;
                for (int i = 0; i < 4; i++) {
                    if (!isxdigit((unsigned char)*c->p)) return false;
                    c->p++;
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

static bool j_number(JsonCursor *c) {
    if (*c->p == '-') c->p++;
    if (!isdigit((unsigned char)*c->p)) return false;
    if (*c->p == '0') {
        c->p++;
    } else {
        while (isdigit((unsigned char)*c->p)) c->p++;
    }
    if (*c->p == '.') {
        c->p++;
        if (!isdigit((unsigned char)*c->p)) return false;
        while (isdigit((unsigned char)*c->p)) c->p++;
    }
    if (*c->p == 'e' || *c->p == 'E') {
        c->p++;
        if (*c->p == '+' || *c->p == '-') c->p++;
        if (!isdigit((unsigned char)*c->p)) return false;
        while (isdigit((unsigned char)*c->p)) c->p++;
    }
    return true;
}

static bool j_array(JsonCursor *c) {
    if (*c->p != '[') return false;
    c->p++;
    j_ws(c);
    if (*c->p == ']') { c->p++; return true; }
    for (;;) {
        j_ws(c);
        if (!j_value(c)) return false;
        j_ws(c);
        if (*c->p == ',') { c->p++; continue; }
        if (*c->p == ']') { c->p++; return true; }
        return false;
    }
}

static bool j_object(JsonCursor *c) {
    if (*c->p != '{') return false;
    c->p++;
    j_ws(c);
    if (*c->p == '}') { c->p++; return true; }
    for (;;) {
        j_ws(c);
        if (!j_string(c)) return false;
        j_ws(c);
        if (*c->p != ':') return false;
        c->p++;
        j_ws(c);
        if (!j_value(c)) return false;
        j_ws(c);
        if (*c->p == ',') { c->p++; continue; }
        if (*c->p == '}') { c->p++; return true; }
        return false;
    }
}

static bool j_value(JsonCursor *c) {
    j_ws(c);
    if (*c->p == '{') return j_object(c);
    if (*c->p == '[') return j_array(c);
    if (*c->p == '"') return j_string(c);
    if (*c->p == '-' || isdigit((unsigned char)*c->p)) return j_number(c);
    if (strncmp(c->p, "true", 4) == 0)  { c->p += 4; return true; }
    if (strncmp(c->p, "false", 5) == 0) { c->p += 5; return true; }
    if (strncmp(c->p, "null", 4) == 0)  { c->p += 4; return true; }
    return false;
}

static bool json_is_valid(const char *s) {
    JsonCursor c = { s };
    if (!j_value(&c)) return false;
    j_ws(&c);
    return *c.p == '\0';
}

/* =========================================================================
 * 1. Room Code & Experimental Canonicalization Tests
 * ========================================================================= */

static void test_code_and_experimental(void) {
    assert(sh_room_code_valid("ABCD"));
    assert(sh_room_code_valid("ZZZZ"));
    assert(!sh_room_code_valid("ABID")); /* 'I' forbidden */
    assert(!sh_room_code_valid("ABOD")); /* 'O' forbidden */
    assert(!sh_room_code_valid("AB1D")); /* digits forbidden */
    assert(!sh_room_code_valid("abcd")); /* lowercase forbidden */
    assert(!sh_room_code_valid("ABC"));
    assert(!sh_room_code_valid("ABCDE"));

    uint32_t k = sh_room_code_pack("WXYZ");
    assert(k != 0u);
    char out[5];
    sh_room_code_unpack(k, out);
    assert(strcmp(out, "WXYZ") == 0);

    assert(sh_exp_valid_capacity(SH_ROOM_SOLO, 1));
    assert(!sh_exp_valid_capacity(SH_ROOM_SOLO, 4));
    assert(sh_exp_valid_capacity(SH_ROOM_COOP, 4));
    assert(sh_exp_valid_capacity(SH_ROOM_COOP, 8));
    assert(sh_exp_valid_capacity(SH_ROOM_COOP, 12));
    assert(sh_exp_valid_capacity(SH_ROOM_COOP, 16));
    assert(sh_exp_valid_capacity(SH_ROOM_COOP, 20));
    assert(!sh_exp_valid_capacity(SH_ROOM_COOP, 6));

    /* disableDuckLord stripped at cap <= 4; staticPoolSplit stripped when disableSharedPool set */
    uint32_t f4 = sh_exp_canonicalize(SH_EXP_DISABLE_DUCK_LORD | SH_EXP_DISABLE_SHARED | SH_EXP_STATIC_POOL_SPLIT,
                                      SH_ROOM_COOP, 4);
    assert(f4 == SH_EXP_DISABLE_SHARED);
    uint32_t f8 = sh_exp_canonicalize(SH_EXP_DISABLE_DUCK_LORD | SH_EXP_STATIC_POOL_SPLIT, SH_ROOM_COOP, 8);
    assert(f8 == (SH_EXP_DISABLE_DUCK_LORD | SH_EXP_STATIC_POOL_SPLIT));

    uint64_t k_std4 = sh_exp_option_key(0, 4, 100, 100);
    uint64_t k_std8 = sh_exp_option_key(0, 8, 100, 100);
    uint64_t k_rev4 = sh_exp_option_key(SH_EXP_REVIVAL, 4, 100, 100);
    uint64_t k_hp4  = sh_exp_option_key(0, 4, 150, 100);
    assert(k_std4 != k_std8 && k_std4 != k_rev4 && k_std4 != k_hp4);
    assert(!sh_exp_key_is_ruled(k_std4));
    assert(!sh_exp_key_is_ruled(k_std8));
    assert(sh_exp_key_is_ruled(k_rev4));
    assert(sh_exp_key_is_ruled(k_hp4));
}

/* =========================================================================
 * 2. Lobby O(1) Caps (Global, Per-Addr, LAN Exempt, Match Batch, Bots)
 * ========================================================================= */

static void test_lobby_o1_caps(void) {
    ShLobby *lobby = sh_lobby_create(64, 32);
    assert(lobby != NULL);

    ShLobbyCaps caps = {
        .online_limit = 5,
        .max_rooms = 3,
        .max_rooms_per_addr = 1,
        .max_matches_per_addr = 1,
        .max_bots = 3,
        .max_bots_per_addr = 2,
        .maintenance = 0
    };
    sh_lobby_set_caps(lobby, &caps);

    ShLobbyErr err = SH_LOBBY_OK;
    int32_t s0 = sh_lobby_register_session(lobby, "p0", "Alice", 0x1001ULL, false, 1000, &err);
    int32_t s1 = sh_lobby_register_session(lobby, "p1", "Bob",   0x1001ULL, false, 1000, &err);
    int32_t s2 = sh_lobby_register_session(lobby, "p2", "Lan1",  0ULL,      false, 1000, &err);
    int32_t s3 = sh_lobby_register_session(lobby, "p3", "Lan2",  0ULL,      false, 1000, &err);
    int32_t s4 = sh_lobby_register_session(lobby, "p4", "Carol", 0x2002ULL, false, 1000, &err);
    assert(s0 >= 0 && s1 >= 0 && s2 >= 0 && s3 >= 0 && s4 >= 0);
    assert(sh_lobby_online_count(lobby) == 5u);

    /* Online limit enforced */
    int32_t s5 = sh_lobby_register_session(lobby, "p5", "Full", 0x3003ULL, false, 1000, &err);
    assert(s5 < 0 && err == SH_LOBBY_ERR_SERVER_FULL);

    ShLobbyRoomCreateOpts opts = { .mode = SH_ROOM_COOP, .difficulty = SH_DIFF_FUNNY, .capacity = 4 };
    int32_t r0 = sh_lobby_create_room(lobby, s0, &opts, 1000, &err);
    assert(r0 >= 0 && err == SH_LOBBY_OK);

    /* Same addr_hash blocked by max_rooms_per_addr = 1 */
    int32_t r1_fail = sh_lobby_create_room(lobby, s1, &opts, 1000, &err);
    assert(r1_fail < 0 && err == SH_LOBBY_ERR_LIMIT);

    /* Host s0 replacing their own sole-human room succeeds despite max_rooms_per_addr = 1! */
    int32_t r0b = sh_lobby_create_room(lobby, s0, &opts, 1001, &err);
    assert(r0b >= 0 && err == SH_LOBBY_OK);
    assert(sh_lobby_room_count(lobby) == 1u);

    /* addr_hash = 0 (LAN/loopback) is exempt from per-addr caps */
    int32_t r_lan1 = sh_lobby_create_room(lobby, s2, &opts, 1002, &err);
    int32_t r_lan2 = sh_lobby_create_room(lobby, s3, &opts, 1003, &err);
    assert(r_lan1 >= 0 && r_lan2 >= 0);
    assert(sh_lobby_room_count(lobby) == 3u);

    /* Global max_rooms = 3 blocks Carol */
    int32_t r_carol_fail = sh_lobby_create_room(lobby, s4, &opts, 1004, &err);
    assert(r_carol_fail < 0 && err == SH_LOBBY_ERR_LIMIT);

    /* Bot caps: max_bots_per_addr = 2 on s0's room, max_bots = 3 globally */
    int8_t bs = -1;
    assert(sh_lobby_add_bot(lobby, s0, "Bot1", "band_a", &bs) == SH_LOBBY_OK && bs == 1);
    assert(sh_lobby_add_bot(lobby, s0, "Bot2", "band_b", &bs) == SH_LOBBY_OK && bs == 2);
    assert(sh_lobby_add_bot(lobby, s0, "Bot3", NULL, &bs) == SH_LOBBY_ERR_LIMIT); /* per-addr bot cap */
    assert(sh_lobby_add_bot(lobby, s2, "LanBot1", NULL, &bs) == SH_LOBBY_OK);
    assert(sh_lobby_add_bot(lobby, s2, "LanBot2", NULL, &bs) == SH_LOBBY_ERR_LIMIT); /* global max_bots=3 */
    assert(sh_lobby_bot_count(lobby) == 3u);

    /* Match cap: start match on r0b charges 0x1001 */
    assert(sh_lobby_start_match(lobby, r0b, 2000) == SH_LOBBY_OK);
    uint64_t check_addrs[2] = { 0x2002ULL, 0x1001ULL };
    assert(sh_lobby_check_match_cap(lobby, check_addrs, 2) == SH_LOBBY_ERR_LIMIT);
    uint64_t ok_addrs[2] = { 0x2002ULL, 0ULL };
    assert(sh_lobby_check_match_cap(lobby, ok_addrs, 2) == SH_LOBBY_OK);
    assert(sh_lobby_end_match(lobby, r0b, 3000) == SH_LOBBY_OK);
    assert(sh_lobby_check_match_cap(lobby, check_addrs, 2) == SH_LOBBY_OK);

    /* Maintenance blocks room/match caps */
    caps.maintenance = 1;
    sh_lobby_set_caps(lobby, &caps);
    assert(sh_lobby_check_room_cap(lobby, 0ULL, -1) == SH_LOBBY_ERR_MAINTENANCE);
    assert(sh_lobby_check_match_cap(lobby, ok_addrs, 2) == SH_LOBBY_ERR_MAINTENANCE);
    caps.maintenance = 0;
    sh_lobby_set_caps(lobby, &caps);

    /* Dispose rooms -> counters return to 0 cleanly */
    assert(sh_lobby_dispose_room(lobby, r0b) == SH_LOBBY_OK);
    assert(sh_lobby_dispose_room(lobby, r_lan1) == SH_LOBBY_OK);
    assert(sh_lobby_dispose_room(lobby, r_lan2) == SH_LOBBY_OK);
    assert(sh_lobby_room_count(lobby) == 0u);
    assert(sh_lobby_bot_count(lobby) == 0u);

    sh_lobby_destroy(lobby);
}

/* =========================================================================
 * 3. Room Mutations: Non-Compacting Seats, Host Migration, Shrink, Spectators
 * ========================================================================= */

static void test_room_mutations_and_invariants(void) {
    ShLobby *lobby = sh_lobby_create(32, 16);
    ShLobbyErr err = SH_LOBBY_OK;
    int32_t s0 = sh_lobby_register_session(lobby, "u0", "Host", 1, true, 1000, &err);
    int32_t s1 = sh_lobby_register_session(lobby, "u1", "P1",   2, false, 1000, &err);
    int32_t s2 = sh_lobby_register_session(lobby, "u2", "P2",   3, false, 1000, &err);
    int32_t s3 = sh_lobby_register_session(lobby, "u3", "P3",   4, false, 1000, &err);
    int32_t s4 = sh_lobby_register_session(lobby, "u4", "P4",   5, false, 1000, &err);

    ShLobbyRoomCreateOpts opts = { .mode = SH_ROOM_COOP, .difficulty = SH_DIFF_HARD, .capacity = 8 };
    int32_t ridx = sh_lobby_create_room(lobby, s0, &opts, 1000, &err);
    assert(ridx >= 0);
    uint32_t code = sh_lobby_get_room(lobby, ridx)->code_key;

    assert(sh_lobby_join_room(lobby, s1, code, 1001) == SH_LOBBY_OK);
    assert(sh_lobby_join_room(lobby, s2, code, 1002) == SH_LOBBY_OK);
    assert(sh_lobby_join_room(lobby, s3, code, 1003) == SH_LOBBY_OK);
    assert(sh_lobby_get_session(lobby, s1)->seat_idx == 1);
    assert(sh_lobby_get_session(lobby, s2)->seat_idx == 2);
    assert(sh_lobby_get_session(lobby, s3)->seat_idx == 3);

    /* Seats NEVER compact: s1 leaves -> s2 stays at seat 2, s3 stays at seat 3, s4 takes seat 1 */
    bool disposed = false;
    assert(sh_lobby_leave_room(lobby, s1, 1004, &disposed) == SH_LOBBY_OK && !disposed);
    assert(sh_lobby_get_room(lobby, ridx)->seats[1].occupied == 0);
    assert(sh_lobby_get_room(lobby, ridx)->seats[2].session_idx == s2);
    assert(sh_lobby_join_room(lobby, s4, code, 1005) == SH_LOBBY_OK);
    assert(sh_lobby_get_session(lobby, s4)->seat_idx == 1);
    assert(sh_lobby_get_session(lobby, s2)->seat_idx == 2);

    /* Add bot at seat 4 -> capacity shrink to 4 MUST FAIL because seat 4 is occupied! */
    int8_t bseat = -1;
    assert(sh_lobby_add_bot(lobby, s0, "AI-4", NULL, &bseat) == SH_LOBBY_OK && bseat == 4);
    assert(sh_lobby_set_ready(lobby, s4, true) == SH_LOBBY_OK);
    assert(sh_lobby_set_ready(lobby, s2, true) == SH_LOBBY_OK);
    assert(sh_lobby_set_experimental(lobby, s0, SH_EXP_REVIVAL, 4, 100, 100) == SH_LOBBY_ERR_ROOM_FULL);
    /* Ready flags untouched after rejected shrink */
    assert(sh_lobby_get_room(lobby, ridx)->seats[1].ready == 1);
    assert(sh_lobby_get_room(lobby, ridx)->seats[2].ready == 1);

    /* Remove bot at seat 4 -> shrink to 4 now succeeds and un-readies all non-host humans */
    assert(sh_lobby_remove_bot(lobby, s0, 4) == SH_LOBBY_OK);
    assert(sh_lobby_set_ready(lobby, s0, true) == SH_LOBBY_OK);
    assert(sh_lobby_set_experimental(lobby, s0, SH_EXP_REVIVAL, 4, 150, 125) == SH_LOBBY_OK);
    assert(sh_lobby_get_room(lobby, ridx)->capacity == 4);
    assert(sh_lobby_get_room(lobby, ridx)->seats[0].ready == 1); /* host kept ready */
    assert(sh_lobby_get_room(lobby, ridx)->seats[1].ready == 0); /* non-host un-readied */
    assert(sh_lobby_get_room(lobby, ridx)->seats[2].ready == 0);

    /* Host migration: disconnect s4 (seat 1), leave s0 (host) -> s2 (seat 2, connected) beats s4 (seat 1, disconnected)! */
    assert(sh_lobby_set_connected(lobby, s4, false, 1100) == SH_LOBBY_OK);
    assert(sh_lobby_leave_room(lobby, s0, 1101, &disposed) == SH_LOBBY_OK && !disposed);
    assert(sh_lobby_get_room(lobby, ridx)->host_session_idx == s2);

    /* Leave s2 & s3 -> only disconnected s4 remains, becomes host! */
    assert(sh_lobby_leave_room(lobby, s2, 1102, &disposed) == SH_LOBBY_OK && !disposed);
    assert(sh_lobby_get_room(lobby, ridx)->host_session_idx == s3);
    assert(sh_lobby_leave_room(lobby, s3, 1103, &disposed) == SH_LOBBY_OK && !disposed);
    assert(sh_lobby_get_room(lobby, ridx)->host_session_idx == s4);

    /* Reconnect s4, add bot, try become_spectator -> MUST FAIL (no other connected human!) */
    assert(sh_lobby_set_connected(lobby, s4, true, 1200) == SH_LOBBY_OK);
    assert(sh_lobby_add_bot(lobby, s4, "BotOnly", NULL, &bseat) == SH_LOBBY_OK);
    assert(sh_lobby_become_spectator(lobby, s4) == SH_LOBBY_ERR_NOT_READY);

    /* Join s0 & disconnect s0 -> s4 still cannot become spectator because s0 is disconnected */
    assert(sh_lobby_join_room(lobby, s0, code, 1201) == SH_LOBBY_OK);
    assert(sh_lobby_set_connected(lobby, s0, false, 1202) == SH_LOBBY_OK);
    assert(sh_lobby_become_spectator(lobby, s4) == SH_LOBBY_ERR_NOT_READY);

    /* Reconnect s0 -> now s4 (host) can become spectator, host migrates to s0! */
    assert(sh_lobby_set_connected(lobby, s0, true, 1203) == SH_LOBBY_OK);
    assert(sh_lobby_become_spectator(lobby, s4) == SH_LOBBY_OK);
    assert(sh_lobby_get_room(lobby, ridx)->host_session_idx == s0);
    assert(sh_lobby_get_session(lobby, s4)->is_spectator == 1);

    /* Unlimited spectators: add 6 more spectators (spills past 4 inline slots to heap!) */
    for (int i = 0; i < 6; i++) {
        char pid[16];
        snprintf(pid, sizeof(pid), "sp%d", i);
        int32_t sp = sh_lobby_register_session(lobby, pid, pid, 100u + (uint64_t)i, false, 1300, &err);
        assert(sp >= 0);
        assert(sh_lobby_spectate(lobby, sp, code) == SH_LOBBY_OK);
    }
    uint32_t spec_cnt = 0;
    const ShSpectator *specs = sh_lobby_room_spectators(sh_lobby_get_room(lobby, ridx), &spec_cnt);
    assert(specs != NULL && spec_cnt == 7u);

    /* Last seated human leaves -> room disposed even with bot + 7 spectators! */
    assert(sh_lobby_leave_room(lobby, s0, 1400, &disposed) == SH_LOBBY_OK && disposed);
    assert(sh_lobby_room_count(lobby) == 0u);
    assert(sh_lobby_bot_count(lobby) == 0u);
    assert(sh_lobby_get_session(lobby, s4)->room_idx == -1);

    sh_lobby_destroy(lobby);
}

/* =========================================================================
 * 4. Public Room List Indexing, Sort Order, Exclusions & Cached JSON
 * ========================================================================= */

static void test_room_list_and_json(void) {
    ShLobby *lobby = sh_lobby_create(256, 128);
    ShLobbyErr err = SH_LOBBY_OK;

    /* Create 60 listed rooms with varying free seats and creation timestamps */
    int32_t hosts[65];
    int32_t rooms[65];
    for (int i = 0; i < 60; i++) {
        char pid[16], nm[24];
        snprintf(pid, sizeof(pid), "h%d", i);
        snprintf(nm, sizeof(nm), "Host\"%d\\", i); /* includes quotes & backslash for JSON escape test */
        hosts[i] = sh_lobby_register_session(lobby, pid, nm, 0, false, 1000 + i, &err);
        ShLobbyRoomCreateOpts opts = {
            .mode = SH_ROOM_COOP,
            .difficulty = (uint8_t)(i % SH_DIFF_COUNT),
            .source = SH_SRC_PRIVATE,
            .capacity = (i % 2 == 0) ? 8 : 12,
            .listed = 1
        };
        rooms[i] = sh_lobby_create_room(lobby, hosts[i], &opts, 5000 - i * 10, &err);
        assert(rooms[i] >= 0);
    }

    /* Make room 5 have 1 free seat (7 bots + 1 host), room 10 have 1 free seat but older timestamp */
    for (int b = 0; b < 6; b++) {
        assert(sh_lobby_add_bot(lobby, hosts[5], "B", NULL, NULL) == SH_LOBBY_OK);  /* cap 12 -> 7 filled, 5 free */
    }
    for (int b = 0; b < 6; b++) {
        assert(sh_lobby_add_bot(lobby, hosts[2], "B", NULL, NULL) == SH_LOBBY_OK);  /* cap 8 -> 7 filled, 1 free, ts=4980 */
        assert(sh_lobby_add_bot(lobby, hosts[4], "B", NULL, NULL) == SH_LOBBY_OK);  /* cap 8 -> 7 filled, 1 free, ts=4960 */
    }
    /* Room 4 (ts=4960, free=1) MUST rank before Room 2 (ts=4980, free=1)! */

    /* Exclusions: console, test, modded, queued, manual_pending, full, host disconnected */
    int32_t h_ex = sh_lobby_register_session(lobby, "hex", "Ex", 0, false, 1000, &err);
    ShLobbyRoomCreateOpts ex_opts = { .mode = SH_ROOM_COOP, .capacity = 8, .exp_flags = SH_EXP_CONSOLE, .listed = 1 };
    int32_t r_con = sh_lobby_create_room(lobby, h_ex, &ex_opts, 100, &err);
    assert(sh_lobby_get_room(lobby, r_con)->listed == 0); /* console room cannot be listed */

    /* Queued drops room 4 off list, un-queued brings it back */
    assert(sh_lobby_set_queued(lobby, rooms[4], true) == SH_LOBBY_OK);
    ShRoomListEntry entries[SH_ROOM_LIST_MAX];
    uint32_t cnt = sh_lobby_list_rooms(lobby, entries, SH_ROOM_LIST_MAX);
    assert(cnt == SH_ROOM_LIST_MAX); /* capped at 50 */
    assert(entries[0].room_idx == rooms[2]); /* room 4 was queued */

    assert(sh_lobby_set_queued(lobby, rooms[4], false) == SH_LOBBY_OK);
    cnt = sh_lobby_list_rooms(lobby, entries, SH_ROOM_LIST_MAX);
    assert(cnt == SH_ROOM_LIST_MAX);
    assert(entries[0].room_idx == rooms[4]); /* free=1, created_at=4960 */
    assert(entries[1].room_idx == rooms[2]); /* free=1, created_at=4980 */
    for (uint32_t i = 1; i < cnt; i++) {
        assert(entries[i - 1].free_seats < entries[i].free_seats ||
               (entries[i - 1].free_seats == entries[i].free_seats &&
                entries[i - 1].created_at_ms <= entries[i].created_at_ms));
    }

    /* Host disconnect removes room 4 from list immediately */
    assert(sh_lobby_set_connected(lobby, hosts[4], false, 6000) == SH_LOBBY_OK);
    cnt = sh_lobby_list_rooms(lobby, entries, SH_ROOM_LIST_MAX);
    assert(entries[0].room_idx == rooms[2]);
    assert(sh_lobby_set_connected(lobby, hosts[4], true, 6001) == SH_LOBBY_OK);
    cnt = sh_lobby_list_rooms(lobby, entries, SH_ROOM_LIST_MAX);
    assert(entries[0].room_idx == rooms[4]);

    /* Emit room.list JSON (dirty build + cached hit) and validate strict JSON */
    char *json = (char *)malloc(65536);
    int32_t n1 = sh_lobby_emit_room_list_json(lobby, json, 65536);
    assert(n1 > 20 && json_is_valid(json));
    char *json2 = (char *)malloc(65536);
    int32_t n2 = sh_lobby_emit_room_list_json(lobby, json2, 65536);
    assert(n1 == n2 && strcmp(json, json2) == 0);

    /* Validate presence.state & room.state JSON (including solo 4-slot DTO) */
    char buf[4096];
    int32_t pn = sh_lobby_emit_presence_json(lobby, 42, 999999, buf, sizeof(buf));
    assert(pn > 0 && json_is_valid(buf) && strstr(buf, "\"t\":\"presence.state\"") != NULL);

    int32_t rn = sh_lobby_emit_room_state_json(lobby, rooms[4], 999999, buf, sizeof(buf));
    assert(rn > 0 && json_is_valid(buf) && strstr(buf, "\"listed\":true") != NULL);

    int32_t h_solo = sh_lobby_register_session(lobby, "solo0", "Solo", 0, false, 1000, &err);
    ShLobbyRoomCreateOpts solo_opts = { .mode = SH_ROOM_SOLO, .difficulty = SH_DIFF_NORMAL };
    int32_t r_solo = sh_lobby_create_room(lobby, h_solo, &solo_opts, 1000, &err);
    int32_t sn = sh_lobby_emit_room_state_json(lobby, r_solo, 1000, buf, sizeof(buf));
    assert(sn > 0 && json_is_valid(buf) && strstr(buf, ",null,null,null]") != NULL);

    free(json);
    free(json2);
    sh_lobby_destroy(lobby);
}

/* =========================================================================
 * 5. Presence Split Slicing & Grace Timer Min-Heap Sweeper
 * ========================================================================= */

static void test_presence_and_grace_heap(void) {
    ShLobby *lobby = sh_lobby_create(32, 16);
    sh_lobby_set_grace_ms(lobby, 5000);
    ShLobbyErr err = SH_LOBBY_OK;

    int32_t s0 = sh_lobby_register_session(lobby, "m0", "M0", 0, false, 1000, &err);
    int32_t s1 = sh_lobby_register_session(lobby, "m1", "M1", 0, false, 1000, &err);
    int32_t s2 = sh_lobby_register_session(lobby, "l0", "L0", 0, false, 1000, &err);

    ShLobbyRoomCreateOpts opts = { .mode = SH_ROOM_COOP, .capacity = 4 };
    int32_t rm = sh_lobby_create_room(lobby, s0, &opts, 1000, &err);
    assert(sh_lobby_join_room(lobby, s1, sh_lobby_get_room(lobby, rm)->code_key, 1000) == SH_LOBBY_OK);
    assert(sh_lobby_start_match(lobby, rm, 1000) == SH_LOBBY_OK);

    /* Lobby-only slice must ONLY yield s2, never in-match s0/s1 */
    uint32_t cursor = 0;
    int32_t out[8];
    uint32_t n = sh_lobby_collect_presence_slice(lobby, 2000, SH_PRESENCE_LOBBY_ONLY, &cursor, out, 8);
    assert(n == 1u && out[0] == s2);

    /* Match-due slice at t=2000 yields s0/s1 (since presence_sent_ms=0 -> 2000-0 < 10000? wait: 2000 < 10000!) */
    cursor = 0;
    n = sh_lobby_collect_presence_slice(lobby, 2000, SH_PRESENCE_MATCH_DUE, &cursor, out, 8);
    assert(n == 0u);
    /* At t=12000 (>= 10s), match-due yields s0 and s1 */
    cursor = 0;
    n = sh_lobby_collect_presence_slice(lobby, 12000, SH_PRESENCE_MATCH_DUE, &cursor, out, 8);
    assert(n == 2u);
    /* At t=15000 (< 10s since 12000), match-due yields 0, but FORCE_ALL yields all 3 */
    cursor = 0;
    n = sh_lobby_collect_presence_slice(lobby, 15000, SH_PRESENCE_MATCH_DUE, &cursor, out, 8);
    assert(n == 0u);
    cursor = 0;
    n = sh_lobby_collect_presence_slice(lobby, 15000, SH_PRESENCE_FORCE_ALL, &cursor, out, 8);
    assert(n == 3u);

    /* Grace timer min-heap: create lobby room with s2 & s3, disconnect s2 at t=20000 (expires 25000) */
    int32_t s3 = sh_lobby_register_session(lobby, "l1", "L1", 0, false, 15000, &err);
    int32_t rl = sh_lobby_create_room(lobby, s2, &opts, 15000, &err);
    assert(sh_lobby_join_room(lobby, s3, sh_lobby_get_room(lobby, rl)->code_key, 15000) == SH_LOBBY_OK);
    assert(sh_lobby_set_connected(lobby, s2, false, 20000) == SH_LOBBY_OK);
    assert(sh_lobby_set_connected(lobby, s3, false, 21000) == SH_LOBBY_OK);
    /* Reconnect s3 -> cancels s3's grace timer */
    assert(sh_lobby_set_connected(lobby, s3, true, 22000) == SH_LOBBY_OK);

    ShLobbyExpireEvent evs[4];
    assert(sh_lobby_sweep_expired(lobby, 24999, evs, 4) == 0u);
    uint32_t swept = sh_lobby_sweep_expired(lobby, 25000, evs, 4);
    assert(swept == 1u);
    assert(evs[0].session_idx == s2 && evs[0].room_disposed == 0 && evs[0].new_host_session_idx == s3);
    assert(sh_lobby_sweep_expired(lobby, 30000, evs, 4) == 0u);

    sh_lobby_destroy(lobby);
}

/* =========================================================================
 * 6. Matchmaking Invariants: needsParty, FIFO Lexicographic Tie-Break,
 *    Multi-Capacity DESC, Non-Blocking Parties, Break Offer Semantics
 * ========================================================================= */

static ShMmJoinReq make_solo(uint32_t sid, uint8_t rules, const uint8_t *caps, uint8_t ccnt,
                             const uint8_t *diffs, uint8_t dcnt) {
    ShMmJoinReq r;
    memset(&r, 0, sizeof(r));
    r.matchmaking_ver = 2;
    r.version_hash = 0;
    r.member_count = 1;
    r.member_session_ids[0] = sid;
    r.rules_mask = rules;
    r.cap_count = ccnt;
    memcpy(r.caps, caps, ccnt);
    r.diff_count = dcnt;
    memcpy(r.diffs, diffs, dcnt);
    r.enemy_hp_mul_x100 = 100;
    r.enemy_atk_mul_x100 = 100;
    return r;
}

static ShMmJoinReq make_party(const uint32_t *sids, uint8_t cnt, uint32_t room_key,
                              uint8_t cap, uint8_t diff, uint32_t exp_flags) {
    ShMmJoinReq r;
    memset(&r, 0, sizeof(r));
    r.matchmaking_ver = 2;
    r.version_hash = 0;
    r.room_code_key = room_key;
    r.is_room_party = 1;
    r.member_count = cnt;
    memcpy(r.member_session_ids, sids, cnt * sizeof(uint32_t));
    r.cap_count = 1;
    r.caps[0] = cap;
    r.diff_count = 1;
    r.diffs[0] = diff;
    r.exp_flags = exp_flags;
    r.enemy_hp_mul_x100 = 100;
    r.enemy_atk_mul_x100 = 100;
    return r;
}

static void test_mm_needs_party_and_custom_solo(void) {
    ShMatchmaker *mm = sh_mm_create(NULL);
    ShLobbyErr err = SH_LOBBY_OK;
    uint8_t c4[1] = { 4 };
    uint8_t d0[1] = { SH_DIFF_FUNNY };

    /* 4 experimental-only wildcard solos MUST NOT form a match (needsParty invariant!) */
    for (uint32_t i = 1; i <= 4; i++) {
        ShMmJoinReq req = make_solo(i, SH_RULE_EXPERIMENTAL, c4, 1, d0, 1);
        assert(sh_mm_join(mm, &req, 1000, &err) >= 0);
    }
    assert(sh_mm_waiting_population(mm, 2, 0, SH_DIFF_FUNNY, 4) == 4u);
    assert(sh_mm_pump_pools(mm, 1000, NULL, 0) == 0u);

    /* Custom solo with disableDuckLord at cap=4 MUST be rejected (changes no rule at size 4!) */
    ShMmJoinReq bad_custom = make_solo(99, SH_RULE_CUSTOM, c4, 1, d0, 1);
    bad_custom.exp_flags = SH_EXP_DISABLE_DUCK_LORD;
    assert(sh_mm_join(mm, &bad_custom, 1000, &err) < 0 && err == SH_LOBBY_ERR_BAD_MSG);

    /* Add 1 custom solo bringing SH_EXP_REVIVAL -> now matches with first 3 exp wildcards! */
    ShMmJoinReq custom = make_solo(5, SH_RULE_CUSTOM | SH_RULE_EXPERIMENTAL, c4, 1, d0, 1);
    custom.exp_flags = SH_EXP_REVIVAL;
    assert(sh_mm_join(mm, &custom, 1000, &err) >= 0);

    int32_t offers[4];
    uint32_t oc = sh_mm_pump_pools(mm, 1000, offers, 4);
    assert(oc == 1u);
    const ShMmOffer *o = sh_mm_get_offer(mm, offers[0]);
    assert(o && o->required == 4 && o->exp_flags == SH_EXP_REVIVAL);
    assert(o->party_count == 4);
    /* Must pick earliest FIFO: sessions 1, 2, 3 + bringer 5! */
    assert(sh_mm_get_party(mm, o->party_idxs[0])->member_session_ids[0] == 1u);
    assert(sh_mm_get_party(mm, o->party_idxs[1])->member_session_ids[0] == 2u);
    assert(sh_mm_get_party(mm, o->party_idxs[2])->member_session_ids[0] == 3u);
    assert(sh_mm_get_party(mm, o->party_idxs[3])->member_session_ids[0] == 5u);
    assert(sh_mm_waiting_population(mm, 2, 0, SH_DIFF_FUNNY, 4) == 1u); /* session 4 still waiting */

    sh_mm_destroy(mm);
}

static void test_mm_capacity_desc_and_nonblocking_parties(void) {
    ShMatchmaker *mm = sh_mm_create(NULL);
    ShLobbyErr err = SH_LOBBY_OK;
    uint8_t c48[2] = { 4, 8 };
    uint8_t d0[1] = { SH_DIFF_NORMAL };

    /* 8 solos queuing for both 4 and 8 seats -> required DESC forms ONE 8-seat offer, not two 4-seat offers! */
    for (uint32_t i = 1; i <= 8; i++) {
        ShMmJoinReq req = make_solo(i, SH_RULE_WILDCARD_MASK, c48, 2, d0, 1);
        assert(sh_mm_join(mm, &req, 1000, &err) >= 0);
    }
    int32_t offers[4];
    uint32_t oc = sh_mm_pump_pools(mm, 1000, offers, 4);
    assert(oc == 1u);
    assert(sh_mm_get_offer(mm, offers[0])->required == 8);
    assert(sh_mm_waiting_population(mm, 2, 0, SH_DIFF_NORMAL, 4) == 0u);
    assert(sh_mm_waiting_population(mm, 2, 0, SH_DIFF_NORMAL, 8) == 0u);
    sh_mm_destroy(mm);

    /* Non-blocking indivisible parties: party(3), party(2), party(2) in 4-seat pool -> party(2)+party(2) match! */
    mm = sh_mm_create(NULL);
    uint32_t p3[3] = { 10, 11, 12 };
    uint32_t p2a[2] = { 20, 21 };
    uint32_t p2b[2] = { 30, 31 };
    ShMmJoinReq r3  = make_party(p3,  3, sh_room_code_pack("AAAA"), 4, SH_DIFF_FUNNY, 0);
    ShMmJoinReq r2a = make_party(p2a, 2, sh_room_code_pack("BBBB"), 4, SH_DIFF_FUNNY, 0);
    ShMmJoinReq r2b = make_party(p2b, 2, sh_room_code_pack("CCCC"), 4, SH_DIFF_FUNNY, 0);
    assert(sh_mm_join(mm, &r3,  1000, &err) >= 0);
    assert(sh_mm_join(mm, &r2a, 1001, &err) >= 0);
    assert(sh_mm_join(mm, &r2b, 1002, &err) >= 0);

    oc = sh_mm_pump_pools(mm, 1003, offers, 4);
    assert(oc == 1u);
    const ShMmOffer *o = sh_mm_get_offer(mm, offers[0]);
    assert(o && o->party_count == 2);
    assert(sh_mm_get_party(mm, o->party_idxs[0])->room_code_key == sh_room_code_pack("BBBB"));
    assert(sh_mm_get_party(mm, o->party_idxs[1])->room_code_key == sh_room_code_pack("CCCC"));
    /* Party of 3 stays intact and waiting */
    assert(sh_mm_waiting_population(mm, 2, 0, SH_DIFF_FUNNY, 4) == 3u);
    sh_mm_destroy(mm);
}

static void test_mm_fifo_lexicographic_tiebreak_and_offer_break(void) {
    ShMatchmaker *mm = sh_mm_create(NULL);
    ShLobbyErr err = SH_LOBBY_OK;
    uint8_t c4[1] = { 4 };
    uint8_t d0[1] = { SH_DIFF_ABYSS };

    /* Sequence 1: wildcard solo (BOTH)
     * Sequence 2: experimental party(2) with REVIVAL
     * Sequence 3: wildcard solo (BOTH)
     * Sequence 4: standard solo (STD)
     * Sequence 5: standard solo (STD)
     * Leader = seq 1.
     * Option REVIVAL can pick [seq 2 (sz 2), seq 3 (sz 1)] -> tuple (2, 3).
     * Option STANDARD can pick [seq 3 (sz 1), seq 4 (sz 1), seq 5 (sz 1)] -> tuple (3, 4, 5).
     * Lexicographically (2, 3) < (3, 4, 5), so REVIVAL MUST WIN! */
    ShMmJoinReq s1 = make_solo(1, SH_RULE_WILDCARD_MASK, c4, 1, d0, 1);
    uint32_t p2_ids[2] = { 2, 22 };
    ShMmJoinReq p2 = make_party(p2_ids, 2, sh_room_code_pack("REVX"), 4, SH_DIFF_ABYSS, SH_EXP_REVIVAL);
    ShMmJoinReq s3 = make_solo(3, SH_RULE_WILDCARD_MASK, c4, 1, d0, 1);
    ShMmJoinReq s4 = make_solo(4, SH_RULE_STANDARD, c4, 1, d0, 1);
    ShMmJoinReq s5 = make_solo(5, SH_RULE_STANDARD, c4, 1, d0, 1);

    int32_t pi1 = sh_mm_join(mm, &s1, 1000, &err);
    int32_t pi2 = sh_mm_join(mm, &p2, 1001, &err);
    int32_t pi3 = sh_mm_join(mm, &s3, 1002, &err);
    int32_t pi4 = sh_mm_join(mm, &s4, 1003, &err);
    int32_t pi5 = sh_mm_join(mm, &s5, 1004, &err);
    assert(pi1 >= 0 && pi2 >= 0 && pi3 >= 0 && pi4 >= 0 && pi5 >= 0);

    int32_t offers[4];
    uint32_t oc = sh_mm_pump_pools(mm, 1005, offers, 4);
    assert(oc == 1u);
    const ShMmOffer *o = sh_mm_get_offer(mm, offers[0]);
    assert(o && o->exp_flags == SH_EXP_REVIVAL && o->party_count == 3);
    assert(o->party_idxs[0] == pi1 && o->party_idxs[1] == pi2 && o->party_idxs[2] == pi3);

    /* Accept only session 1; session 3 is UNCONFIRMED; session 22 (in party 2) cancels!
     * Exact party-preserving break: party 2 leaves, BOTH session 1 (confirmed) AND session 3 (unconfirmed!)
     * stay queued with original sequence and SH_MM_REASON_PEER_CANCELLED! */
    bool all_acc = false;
    uint32_t t1 = sh_mm_get_party(mm, pi1)->member_ticket_ids[0];
    uint32_t oid = o->offer_id;
    assert(sh_mm_accept(mm, 1, t1, oid, 1010, &all_acc) == SH_LOBBY_OK && !all_acc);

    uint64_t seq1_before = sh_mm_get_party(mm, pi1)->sequence;
    uint64_t seq3_before = sh_mm_get_party(mm, pi3)->sequence;
    uint32_t t22 = sh_mm_get_party(mm, pi2)->member_ticket_ids[1];
    assert(sh_mm_cancel(mm, 22, t22, 1011) == SH_LOBBY_OK);

    /* Party 2 is gone (both session 2 and 22), while sessions 1, 3, 4, 5 now immediately re-form a STANDARD offer! */
    assert(sh_mm_find_party_by_session(mm, 2) < 0);
    assert(sh_mm_find_party_by_session(mm, 22) < 0);
    assert(sh_mm_get_party(mm, pi1)->sequence == seq1_before);
    assert(sh_mm_get_party(mm, pi3)->sequence == seq3_before);
    assert(sh_mm_offer_count(mm) == 1u);

    /* Now test confirmation_timeout via sweep: only session 1 accepts; sessions 3,4,5 unconfirmed -> drop 3,4,5, keep 1! */
    int32_t o2_idx = sh_mm_get_party(mm, pi1)->offer_idx;
    assert(o2_idx >= 0);
    const ShMmOffer *o2 = sh_mm_get_offer(mm, o2_idx);
    assert(o2->exp_flags == 0u);
    assert(sh_mm_accept(mm, 1, t1, o2->offer_id, 1012, &all_acc) == SH_LOBBY_OK && !all_acc);

    int64_t dl = o2->deadline_ms;
    assert(sh_mm_sweep(mm, dl) >= 1u);
    assert(sh_mm_find_party_by_session(mm, 1) == pi1);
    assert(sh_mm_get_party(mm, pi1)->last_reason == SH_MM_REASON_CONFIRMATION_TIMEOUT);
    assert(sh_mm_find_party_by_session(mm, 3) < 0);
    assert(sh_mm_find_party_by_session(mm, 4) < 0);
    assert(sh_mm_find_party_by_session(mm, 5) < 0);
    assert(sh_mm_waiting_population(mm, 2, 0, SH_DIFF_ABYSS, 4) == 1u);

    sh_mm_destroy(mm);
}

/* =========================================================================
 * 7. Cluster Node Directory Tests (Score, LRU, Lex, Version Host Weight, Sweep)
 * ========================================================================= */

static void test_cluster_directory(void) {
    ShClusterDir *dir = sh_cdir_create(NULL);
    assert(dir != NULL);

    ShClusterNodeReg n_b = { .node_id = "node-b", .generation = "g1", .build = "b1", .protocol = 1, .capacity = 10 };
    ShClusterNodeReg n_a = { .node_id = "node-a", .generation = "g1", .build = "b1", .protocol = 1, .capacity = 10 };
    ShClusterNodeReg n_c = { .node_id = "node-c", .generation = "g1", .build = "b1", .protocol = 1, .capacity = 10 };
    assert(sh_cdir_register(dir, &n_b, 1000) == SH_LOBBY_OK);
    assert(sh_cdir_register(dir, &n_a, 1000) == SH_LOBBY_OK);
    assert(sh_cdir_register(dir, &n_c, 1000) == SH_LOBBY_OK);

    /* Same gen with conflicting capacity -> NODE_CONFLICT */
    ShClusterNodeReg n_a_bad = n_a;
    n_a_bad.capacity = 99;
    assert(sh_cdir_register(dir, &n_a_bad, 1000) == SH_LOBBY_ERR_NODE_CONFLICT);

    /* Heartbeats: node-c has 1 busy version host (ver 100), so its default score gets +4 penalty! */
    uint32_t vers[1] = { 100u };
    uint32_t h_ver[1] = { 100u };
    uint32_t h_cnt[1] = { 1u };
    ShClusterHeartbeat hb_a = { .generation = "g1", .ready = true, .matches = 0, .versions = vers, .version_count = 1, .version_host_limit = 1 };
    ShClusterHeartbeat hb_b = { .generation = "g1", .ready = true, .matches = 0, .versions = vers, .version_count = 1, .version_host_limit = 1 };
    ShClusterHeartbeat hb_c = { .generation = "g1", .ready = true, .matches = 0, .versions = vers, .version_count = 1,
                                .host_versions = h_ver, .host_matches = h_cnt, .host_count = 1, .version_host_limit = 1 };
    assert(sh_cdir_heartbeat(dir, "node-a", &hb_a, 1000));
    assert(sh_cdir_heartbeat(dir, "node-b", &hb_b, 1000));
    assert(sh_cdir_heartbeat(dir, "node-c", &hb_c, 1000));

    /* Default version (0): node-a and node-b both have score=0, selected_at=0 -> strcmp tie-break picks "node-a"! */
    uint32_t sids1[2] = { 101, 102 };
    ShClusterPrepareReq p1 = {
        .assignment_id = "asgn-1", .room_code_key = sh_room_code_pack("AAAA"),
        .build = "b1", .protocol = 1, .mode = SH_ROOM_COOP, .capacity = 4,
        .session_ids = sids1, .session_count = 2
    };
    ShClusterAssignment v1;
    assert(sh_cdir_prepare(dir, &p1, 1000, &v1) == SH_LOBBY_OK);
    assert(strcmp(v1.node_id, "node-a") == 0);
    assert(sh_cdir_node_load(dir, "node-a") == 1u);

    /* Idempotent prepare returns same assignment; conflicting prepare fails */
    assert(sh_cdir_prepare(dir, &p1, 1005, &v1) == SH_LOBBY_OK);
    ShClusterPrepareReq p1_bad = p1;
    p1_bad.room_code_key = sh_room_code_pack("ZZZZ");
    assert(sh_cdir_prepare(dir, &p1_bad, 1005, &v1) == SH_LOBBY_ERR_ASSIGNMENT_CONFLICT);

    /* Commit asgn-1 -> load stays max(committed=1, matches=0) + prepared=0 = 1 */
    assert(sh_cdir_commit(dir, "asgn-1", 1010, &v1) == SH_LOBBY_OK);
    assert(v1.state == SH_CDIR_COMMITTED && sh_cdir_node_load(dir, "node-a") == 1u);
    assert(sh_cdir_by_room(dir, sh_room_code_pack("AAAA"), &v1));
    assert(sh_cdir_by_session(dir, 101, &v1));

    /* Version 100 assignment: node-c already runs ver 100 (score = 0 + 0 = 0), node-b has score = 0 + 4 = 4 -> picks node-c! */
    uint32_t sids2[1] = { 201 };
    ShClusterPrepareReq p2 = {
        .assignment_id = "asgn-2", .room_code_key = sh_room_code_pack("BBBB"),
        .build = "b1", .protocol = 1, .mode = SH_ROOM_COOP, .capacity = 4,
        .version_hash = 100u, .session_ids = sids2, .session_count = 1
    };
    ShClusterAssignment v2;
    assert(sh_cdir_prepare(dir, &p2, 1020, &v2) == SH_LOBBY_OK);
    assert(strcmp(v2.node_id, "node-c") == 0);

    /* Next default match: node-b has score=0, node-a has score=1, node-c has score=1+4=5 -> picks node-b! */
    uint32_t sids3[1] = { 301 };
    ShClusterPrepareReq p3 = {
        .assignment_id = "asgn-3", .room_code_key = sh_room_code_pack("CCCC"),
        .build = "b1", .protocol = 1, .mode = SH_ROOM_COOP, .capacity = 4,
        .session_ids = sids3, .session_count = 1
    };
    ShClusterAssignment v3;
    assert(sh_cdir_prepare(dir, &p3, 1030, &v3) == SH_LOBBY_OK);
    assert(strcmp(v3.node_id, "node-b") == 0);

    /* Prepare timeout sweep after 15,000 ms expires prepared asgn-2 & asgn-3, creates tombstones */
    assert(sh_cdir_sweep(dir, 1030 + 15000) == 2u);
    assert(sh_cdir_prepare(dir, &p3, 1030 + 15001, &v3) == SH_LOBBY_ERR_STALE_ASSIGNMENT);
    /* After tombstone_ms (60,000 ms), tombstone clears */
    assert(sh_cdir_sweep(dir, 1030 + 15000 + 60000) == 2u);

    /* New generation on node-a keeps committed asgn-1 identifiable with owner_available = 0 */
    ShClusterNodeReg n_a_g2 = n_a;
    n_a_g2.generation = "g2";
    assert(sh_cdir_register(dir, &n_a_g2, 80000) == SH_LOBBY_OK);
    assert(sh_cdir_by_room(dir, sh_room_code_pack("AAAA"), &v1) && v1.owner_available == 0);
    assert(sh_cdir_release(dir, "asgn-1", 80001));
    assert(!sh_cdir_by_room(dir, sh_room_code_pack("AAAA"), &v1));

    /* LRU tie-break + departed_mask + spectator/player attach/detach */
    assert(sh_cdir_heartbeat(dir, "node-a", &(ShClusterHeartbeat){ .generation = "g2", .ready = true, .matches = 0 }, 80100));
    assert(sh_cdir_heartbeat(dir, "node-b", &hb_b, 80100));
    uint32_t sids4[2] = { 401, 402 };
    ShClusterPrepareReq p4 = {
        .assignment_id = "asgn-4", .room_code_key = sh_room_code_pack("DDDD"),
        .build = "b1", .protocol = 1, .mode = SH_ROOM_COOP, .capacity = 4,
        .session_ids = sids4, .session_count = 2, .departed_mask = (1u << 1) /* 402 departed */
    };
    ShClusterAssignment v4;
    assert(sh_cdir_prepare(dir, &p4, 80100, &v4) == SH_LOBBY_OK);
    assert(strcmp(v4.node_id, "node-a") == 0); /* g2 reset selected_at=0 < node-b's selected_at! */
    assert(sh_cdir_commit(dir, "asgn-4", 80105, &v4) == SH_LOBBY_OK);
    /* Session 402 was departed so NOT claimed by asgn-4 */
    assert(!sh_cdir_by_session(dir, 402, &v4));
    assert(sh_cdir_by_session(dir, 401, &v4));
    /* Spectator attach/detach & role conflict */
    assert(sh_cdir_attach_spectator(dir, "asgn-4", 401) == SH_LOBBY_ERR_ROLE_CONFLICT);
    assert(sh_cdir_attach_spectator(dir, "asgn-4", 500) == SH_LOBBY_OK);
    assert(sh_cdir_by_session(dir, 500, &v4));
    assert(sh_cdir_detach_spectator(dir, "asgn-4", 500));
    assert(!sh_cdir_by_session(dir, 500, &v4));
    /* Player attach/detach */
    assert(sh_cdir_attach_player(dir, "asgn-4", 501) == SH_LOBBY_OK);
    assert(sh_cdir_by_session(dir, 501, &v4));
    assert(sh_cdir_detach_player(dir, "asgn-4", 501));
    assert(!sh_cdir_by_session(dir, 501, &v4));

    sh_cdir_destroy(dir);
}

/* =========================================================================
 * 8. 20-Player Matchmade Room Batch Caps & Grace Min-Heap Stress
 * ========================================================================= */

static void test_matchmade_20p_and_grace_stress(void) {
    ShLobby *lobby = sh_lobby_create(1200, 600);
    ShLobbyCaps caps = {
        .max_rooms = 1000,
        .max_rooms_per_addr = 1,
        .max_matches_per_addr = 1
    };
    sh_lobby_set_caps(lobby, &caps);
    sh_lobby_set_grace_ms(lobby, 1000);

    ShLobbyErr err = SH_LOBBY_OK;
    int32_t sids[20];
    for (int i = 0; i < 20; i++) {
        char pid[16];
        snprintf(pid, sizeof(pid), "mm%d", i);
        /* Two pairs share an addr_hash; others unique */
        uint64_t addr = (i < 4) ? 0xAAAAULL : (0xB000ULL + (uint64_t)i);
        sids[i] = sh_lobby_register_session(lobby, pid, pid, addr, false, 1000, &err);
        assert(sids[i] >= 0);
    }

    ShLobbyRoomCreateOpts opts = { .mode = SH_ROOM_COOP, .difficulty = SH_DIFF_ABYSS, .capacity = 20 };
    int32_t ridx = sh_lobby_create_matchmade_room(lobby, sids, 20, &opts, 1000, &err);
    assert(ridx >= 0 && err == SH_LOBBY_OK);
    assert(sh_lobby_get_room(lobby, ridx)->filled_count == 20);
    assert(sh_lobby_get_room(lobby, ridx)->charged_addr_count == 17); /* 1 shared + 16 unique */

    /* Another player from 0xAAAA is blocked from creating a room (max_rooms_per_addr=1) */
    int32_t extra = sh_lobby_register_session(lobby, "extra", "Ex", 0xAAAAULL, false, 1000, &err);
    ShLobbyRoomCreateOpts popts = { .mode = SH_ROOM_COOP, .capacity = 4 };
    assert(sh_lobby_create_room(lobby, extra, &popts, 1000, &err) < 0 && err == SH_LOBBY_ERR_LIMIT);

    /* Start match -> charges all 17 distinct addrs for match cap */
    assert(sh_lobby_start_match(lobby, ridx, 1000) == SH_LOBBY_OK);
    uint64_t check[1] = { 0xB005ULL };
    assert(sh_lobby_check_match_cap(lobby, check, 1) == SH_LOBBY_ERR_LIMIT);
    assert(sh_lobby_dispose_room(lobby, ridx) == SH_LOBBY_OK);
    assert(sh_lobby_check_match_cap(lobby, check, 1) == SH_LOBBY_OK);

    /* Grace min-heap stress: 500 disconnected rooms with scrambled deadlines */
    caps.max_rooms_per_addr = 0;
    sh_lobby_set_caps(lobby, &caps);
    uint64_t rng = 123456789ULL;
    for (int i = 0; i < 500; i++) {
        char pid[24];
        snprintf(pid, sizeof(pid), "gr_%d", i);
        int32_t s = sh_lobby_register_session(lobby, pid, pid, 0, false, 1000, &err);
        assert(s >= 0);
        int32_t r = sh_lobby_create_room(lobby, s, &popts, 1000, &err);
        assert(r >= 0);
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        int64_t disc_t = 2000 + (int64_t)((rng >> 33) % 500);
        assert(sh_lobby_set_connected(lobby, s, false, disc_t) == SH_LOBBY_OK);
    }
    assert(sh_lobby_room_count(lobby) == 500u);
    uint32_t total_exp = 0;
    for (int64_t t = 3000; t <= 3600; t += 50) {
        ShLobbyExpireEvent evs[64];
        uint32_t got;
        while ((got = sh_lobby_sweep_expired(lobby, t, evs, 64)) > 0u) {
            total_exp += got;
        }
    }
    assert(total_exp == 500u && sh_lobby_room_count(lobby) == 0u);

    sh_lobby_destroy(lobby);
}

/* =========================================================================
 * 9. Matchmaking Bitset Subset-Sum DP vs Brute-Force Oracle Fuzz Test
 * ========================================================================= */

static void test_mm_dp_oracle_fuzz(void) {
    uint64_t rng = 0xDEADBEEFCAFEBABEULL;
    for (int trial = 0; trial < 40; trial++) {
        ShMatchmaker *mm = sh_mm_create(NULL);
        ShLobbyErr err = SH_LOBBY_OK;
        uint8_t required = (trial % 2 == 0) ? 8 : 12;
        uint8_t cap_arr[1] = { required };
        uint8_t diff_arr[1] = { SH_DIFF_HARD };

        /* Generate 10 units (sizes 1..4), mix of room parties with REVIVAL/STD and wildcard solos */
        uint8_t u_sz[10];
        uint8_t u_is_room[10];
        uint32_t u_flags[10];
        uint8_t u_rules[10];
        int32_t u_pidx[10];
        uint32_t next_sid = 1;

        for (int i = 0; i < 10; i++) {
            rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
            uint32_t kind = (uint32_t)((rng >> 40) % 5);
            if (kind < 2) {
                /* Room party size 2..4 */
                u_is_room[i] = 1;
                u_sz[i] = (uint8_t)(2 + ((rng >> 32) % 3));
                u_flags[i] = (kind == 1) ? SH_EXP_REVIVAL : 0u;
                u_rules[i] = 0;
                uint32_t sids[4];
                for (uint8_t k = 0; k < u_sz[i]; k++) sids[k] = next_sid++;
                char code[5] = { (char)('A' + (i % 8)), 'B', 'C', (char)('D' + (trial % 8)), '\0' };
                ShMmJoinReq req = make_party(sids, u_sz[i], sh_room_code_pack(code), required, SH_DIFF_HARD, u_flags[i]);
                u_pidx[i] = sh_mm_join(mm, &req, 1000 + i, &err);
            } else {
                /* Wildcard solo */
                u_is_room[i] = 0;
                u_sz[i] = 1;
                u_flags[i] = 0;
                u_rules[i] = (kind == 2) ? SH_RULE_STANDARD
                           : (kind == 3) ? SH_RULE_EXPERIMENTAL
                           : SH_RULE_WILDCARD_MASK;
                ShMmJoinReq req = make_solo(next_sid++, u_rules[i], cap_arr, 1, diff_arr, 1);
                u_pidx[i] = sh_mm_join(mm, &req, 1000 + i, &err);
            }
            assert(u_pidx[i] >= 0);
        }

        /* Brute-force oracle for leader 0 across the two options (STD=0, REVIVAL) */
        bool oracle_found = false;
        uint32_t oracle_mask = 0;
        uint32_t oracle_flags = 0;
        uint32_t opt_flags_list[2] = { 0u, SH_EXP_REVIVAL };

        for (int oi = 0; oi < 2; oi++) {
            uint32_t of = opt_flags_list[oi];
            bool ruled = (of != 0u);
            uint8_t rbit = ruled ? SH_RULE_EXPERIMENTAL : SH_RULE_STANDARD;
            bool l_brings = (u_is_room[0] && u_flags[0] == of);
            if (u_is_room[0] && !l_brings) continue;
            if (!u_is_room[0] && !(u_rules[0] & rbit)) continue;

            for (uint32_t mask = 0; mask < (1u << 9); mask++) {
                uint32_t sum = u_sz[0];
                bool has_bringer = l_brings;
                bool ok = true;
                for (int j = 0; j < 9; j++) {
                    if (!((mask >> j) & 1u)) continue;
                    int idx = j + 1;
                    bool b = (u_is_room[idx] && u_flags[idx] == of);
                    if (u_is_room[idx] && !b) { ok = false; break; }
                    if (!u_is_room[idx] && !(u_rules[idx] & rbit)) { ok = false; break; }
                    if (b) has_bringer = true;
                    sum += u_sz[idx];
                }
                if (!ok || sum != required) continue;
                if (ruled && !has_bringer) continue;

                /* Compare lexicographically on selected indices (earliest first) */
                bool better = !oracle_found;
                if (!better) {
                    uint32_t diff = mask ^ oracle_mask;
                    if (diff != 0u) {
                        uint32_t lsb = diff & (0u - diff);
                        better = ((mask & lsb) != 0u);
                    }
                }
                if (better) {
                    oracle_found = true;
                    oracle_mask = mask;
                    oracle_flags = of;
                }
            }
        }

        int32_t offers[8];
        uint32_t oc = sh_mm_pump_pools(mm, 2000, offers, 8);
        if (oracle_found) {
            assert(oc >= 1u);
            const ShMmOffer *o = sh_mm_get_offer(mm, offers[0]);
            assert(o != NULL && o->party_idxs[0] == u_pidx[0]);
            assert(o->exp_flags == oracle_flags);
            uint32_t got_mask = 0;
            for (uint8_t k = 1; k < o->party_count; k++) {
                for (int j = 0; j < 9; j++) {
                    if (o->party_idxs[k] == u_pidx[j + 1]) got_mask |= (1u << j);
                }
            }
            assert(got_mask == oracle_mask);
        } else {
            /* Leader 0 must NOT be in any formed offer! */
            assert(sh_mm_get_party(mm, u_pidx[0])->offer_idx < 0);
        }

        sh_mm_destroy(mm);
    }
}

static void test_extended_room_commands(void) {
    ShLobby *lobby = sh_lobby_create(32, 16);
    ShLobbyErr err = SH_LOBBY_OK;

    int32_t h = sh_lobby_register_session(lobby, "h1", "Host", 1, false, 1000, &err);
    int32_t p2 = sh_lobby_register_session(lobby, "p2", "Player2", 2, false, 1000, &err);
    int32_t sp = sh_lobby_register_session(lobby, "sp1", "Spec1", 3, false, 1000, &err);

    ShLobbyRoomCreateOpts opts = { .mode = SH_ROOM_COOP, .difficulty = SH_DIFF_NORMAL };
    int32_t ridx = sh_lobby_create_room(lobby, h, &opts, 1000, &err);
    assert(ridx >= 0 && err == SH_LOBBY_OK);

    const ShRoom *r = sh_lobby_get_room(lobby, ridx);
    assert(strcmp(r->version_str, SH_LOBBY_DEFAULT_VERSION) == 0);
    assert(strcmp(r->mode_id, "mode_multi_normal") == 0);

    /* room.state JSON includes version, modeId, content, experimental, revival */
    char buf[4096];
    int32_t rn = sh_lobby_emit_room_state_json(lobby, ridx, 1000, buf, sizeof(buf));
    assert(rn > 0 && json_is_valid(buf));
    assert(strstr(buf, "\"version\":\"act2autochess\"") == NULL);
    assert(strstr(buf, "\"modeId\":\"mode_multi_normal\"") != NULL);
    assert(strstr(buf, "\"content\":{\"cs\":\"" SH_LOBBY_VANILLA_CS "\",\"vanilla\":true,\"plugins\":[]}") != NULL);

    /* setDifficulty */
    assert(sh_lobby_set_difficulty(lobby, h, SH_DIFF_ABYSS) == SH_LOBBY_OK);
    assert(r->difficulty == SH_DIFF_ABYSS);
    assert(strcmp(r->mode_id, "mode_multi_abyss") == 0);
    assert(sh_lobby_set_difficulty(lobby, p2, SH_DIFF_FUNNY) == SH_LOBBY_ERR_NOT_IN_ROOM);

    /* setAiPicksLast / setAiTakeover */
    assert(sh_lobby_set_ai_picks_last(lobby, h, false) == SH_LOBBY_OK && r->ai_picks_last == 0);
    assert(sh_lobby_set_ai_takeover(lobby, h, true) == SH_LOBBY_OK && r->ai_takeover == 1);

    /* addBot + setBotBand */
    int8_t b1 = -1, b2 = -1;
    assert(sh_lobby_add_bot(lobby, h, "Bot1", NULL, &b1) == SH_LOBBY_OK);
    assert(sh_lobby_add_bot(lobby, h, "Bot2", NULL, &b2) == SH_LOBBY_OK);
    assert(sh_lobby_set_bot_band(lobby, h, b1, "band_yan") == SH_LOBBY_OK);
    assert(sh_lobby_set_bot_band(lobby, h, b2, "band_yan") == SH_LOBBY_ERR_BAD_TARGET); /* dup band */
    assert(sh_lobby_set_bot_band(lobby, h, b1, NULL) == SH_LOBBY_OK);

    /* join + kick + spectate + removeSpectator */
    assert(sh_lobby_join_room(lobby, p2, r->code_key, 1100) == SH_LOBBY_OK);
    assert(sh_lobby_set_mode(lobby, h, SH_ROOM_SOLO) == SH_LOBBY_ERR_ROOM_FULL); /* 2 humans */
    int32_t kicked_sidx = -1;
    assert(sh_lobby_kick_seat(lobby, h, sh_lobby_get_session(lobby, p2)->seat_idx, "p2", 1200, &kicked_sidx) == SH_LOBBY_OK);
    assert(kicked_sidx == p2 && sh_lobby_get_session(lobby, p2)->room_idx == -1);

    assert(sh_lobby_spectate(lobby, sp, r->code_key) == SH_LOBBY_OK);
    int32_t rem_sidx = -1;
    assert(sh_lobby_remove_spectator(lobby, h, "sp1", &rem_sidx) == SH_LOBBY_OK);
    assert(rem_sidx == sp && sh_lobby_get_session(lobby, sp)->room_idx == -1);

    /* setMode coop -> solo removes bots and shrinks capacity to 1 */
    assert(sh_lobby_set_mode(lobby, h, SH_ROOM_SOLO) == SH_LOBBY_OK);
    assert(r->mode == SH_ROOM_SOLO && r->capacity == 1u && r->bot_count == 0u);
    assert(strcmp(r->mode_id, "mode_single_abyss") == 0);
    assert(sh_lobby_bot_count(lobby) == 0u);

    /* setSoloUnlimited works in solo */
    assert(sh_lobby_set_solo_unlimited(lobby, h, true) == SH_LOBBY_OK && r->solo_unlimited == 1u);
    rn = sh_lobby_emit_room_state_json(lobby, ridx, 1200, buf, sizeof(buf));
    assert(rn > 0 && strstr(buf, "\"soloUnlimited\":true") != NULL);

    /* setModeId switches to coop + funny */
    assert(sh_lobby_set_mode_id(lobby, h, "mode_multi_funny") == SH_LOBBY_OK);
    assert(r->mode == SH_ROOM_COOP && r->capacity == 4u && r->difficulty == SH_DIFF_FUNNY && r->solo_unlimited == 0u);
    assert(sh_lobby_set_solo_unlimited(lobby, h, true) == SH_LOBBY_ERR_BAD_TARGET);

    /* proposeVersion validation */
    bool switched = false;
    assert(sh_lobby_propose_version(lobby, h, "act2autochess", 1300, &switched) == SH_LOBBY_ERR_ALREADY);
    assert(sh_lobby_propose_version(lobby, h, "unknown_ver", 1300, &switched) == SH_LOBBY_ERR_VERSION_UNKNOWN);

    /* Post-match likes */
    assert(sh_lobby_join_room(lobby, p2, r->code_key, 1400) == SH_LOBBY_OK);
    assert(sh_lobby_start_match(lobby, ridx, 1500) == SH_LOBBY_OK);
    assert(sh_lobby_end_match(lobby, ridx, 2000) == SH_LOBBY_OK);
    char lbuf[512];
    int32_t llen = 0;
    assert(sh_lobby_like(lobby, h, "p2", lbuf, sizeof(lbuf), &llen) == SH_LOBBY_OK);
    assert(llen > 0 && strstr(lbuf, "\"t\":\"room.likes\"") != NULL && strstr(lbuf, "\"p2\":1") != NULL);
    assert(sh_lobby_like(lobby, h, "p2", lbuf, sizeof(lbuf), &llen) == SH_LOBBY_ERR_ALREADY);
    assert(sh_lobby_like(lobby, h, "h1", lbuf, sizeof(lbuf), &llen) == SH_LOBBY_ERR_BAD_TARGET);

    sh_lobby_destroy(lobby);
}

int main(void) {
    printf("=== Stronghold sh_lobby Unit Tests ===\n");
    RUN_TEST(test_code_and_experimental);
    RUN_TEST(test_lobby_o1_caps);
    RUN_TEST(test_room_mutations_and_invariants);
    RUN_TEST(test_room_list_and_json);
    RUN_TEST(test_presence_and_grace_heap);
    RUN_TEST(test_mm_needs_party_and_custom_solo);
    RUN_TEST(test_mm_capacity_desc_and_nonblocking_parties);
    RUN_TEST(test_mm_fifo_lexicographic_tiebreak_and_offer_break);
    RUN_TEST(test_cluster_directory);
    RUN_TEST(test_matchmade_20p_and_grace_stress);
    RUN_TEST(test_mm_dp_oracle_fuzz);
    RUN_TEST(test_extended_room_commands);
    printf("[test_lobby] ALL %d TESTS PASSED\n", g_passed);
    return 0;
}
