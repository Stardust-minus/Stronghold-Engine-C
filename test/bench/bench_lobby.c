/* test/bench/bench_lobby.c — Production Scale Benchmark for sh_lobby, ShMatchmaker & ShClusterDir
 * Measures:
 *   1. Struct footprints & RSS for 3,000 rooms + 10,000 sessions + 1,000 bots
 *   2. O(1) room/match(20p)/bot cap check throughput
 *   3. room.list dirty-refresh & cached JSON emission latency
 *   4. Presence split-bucket slice & room.state JSON emission latency
 *   5. 2,000-player multi-capacity & party Matchmaking pumpPools() throughput
 *   6. Cluster directory placement throughput across 32 nodes */

#define _POSIX_C_SOURCE 200809L
#include "stronghold/sh_lobby.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static long read_rss_kb(void) {
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return -1;
    char line[256];
    long rss = -1;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "VmRSS:", 6) == 0) {
            sscanf(line + 6, "%ld", &rss);
            break;
        }
    }
    fclose(f);
    return rss;
}

static void bench_lobby_scale(void) {
    const uint32_t N_SESSIONS = 10000;
    const uint32_t N_ROOMS    = 3000;
    const uint32_t N_BOTS     = 1000;

    long rss_before = read_rss_kb();
    double t0 = now_ns();
    ShLobby *lobby = sh_lobby_create(N_SESSIONS, N_ROOMS);
    ShLobbyCaps caps = {
        .online_limit = 20000,
        .max_rooms = 10000,
        .max_rooms_per_addr = 100,
        .max_matches_per_addr = 100,
        .max_bots = 5000,
        .max_bots_per_addr = 100,
        .maintenance = 0
    };
    sh_lobby_set_caps(lobby, &caps);

    int32_t *sidxs = (int32_t *)malloc(N_SESSIONS * sizeof(int32_t));
    int32_t *ridxs = (int32_t *)malloc(N_ROOMS * sizeof(int32_t));
    ShLobbyErr err = SH_LOBBY_OK;

    for (uint32_t i = 0; i < N_SESSIONS; i++) {
        char pid[24], nm[32];
        snprintf(pid, sizeof(pid), "p_%06u", i);
        snprintf(nm, sizeof(nm), "Doctor_%u", i);
        uint64_t addr = 0x10000ULL + (i % 1500u);
        sidxs[i] = sh_lobby_register_session(lobby, pid, nm, addr, false, 1000000 + (int64_t)i, &err);
    }

    /* 3,000 rooms:
     * - 2,000 in-match coop rooms (each with 4 humans = 8,000 in-match sessions)
     * - 300 open listed 8-seat/12-seat lobby rooms
     * - 700 unlisted 4-seat lobby rooms
     * - 1,000 bots distributed across lobby rooms */
    uint32_t cur_s = 0;
    for (uint32_t r = 0; r < N_ROOMS; r++) {
        bool in_m = (r < 2000u);
        bool listed = (!in_m && r < 2300u);
        ShLobbyRoomCreateOpts opts = {
            .mode = SH_ROOM_COOP,
            .difficulty = (uint8_t)(r % SH_DIFF_COUNT),
            .source = SH_SRC_PRIVATE,
            .capacity = listed ? ((r & 1u) ? 12u : 8u) : 4u,
            .listed = listed ? 1u : 0u
        };
        int32_t host = sidxs[cur_s++];
        ridxs[r] = sh_lobby_create_room(lobby, host, &opts, 1000000 + (int64_t)r * 10, &err);
        uint32_t code = sh_lobby_get_room(lobby, ridxs[r])->code_key;
        if (in_m) {
            for (int m = 0; m < 3 && cur_s < N_SESSIONS; m++) {
                sh_lobby_join_room(lobby, sidxs[cur_s++], code, 1000000);
            }
            sh_lobby_start_match(lobby, ridxs[r], 1000000);
        }
    }
    for (uint32_t b = 0; b < N_BOTS; b++) {
        uint32_t r = 2000u + (b % 1000u);
        int32_t host = sh_lobby_get_room(lobby, ridxs[r])->host_session_idx;
        sh_lobby_add_bot(lobby, host, "AI-Unit", "band_std", NULL);
    }
    double setup_ms = (now_ns() - t0) * 1e-6;
    long rss_after = read_rss_kb();

    printf("--- Lobby Scale (3,000 rooms | 10,000 sessions | 1,000 bots | %u open listed) ---\n",
           sh_lobby_listed_count(lobby));
    printf("  Setup time:      %7.2f ms\n", setup_ms);
    printf("  RSS delta:       %7.2f MB (before=%ld KB, after=%ld KB)\n",
           (rss_after >= 0 && rss_before >= 0) ? (double)(rss_after - rss_before) / 1024.0 : 0.0,
           rss_before, rss_after);

    /* 1. O(1) Cap checks throughput */
    volatile uint32_t sink = 0;
    const uint32_t CAP_ITERS = 1000000;
    double tc0 = now_ns();
    for (uint32_t i = 0; i < CAP_ITERS; i++) {
        sink += (uint32_t)sh_lobby_check_room_cap(lobby, 0x10000ULL + (i % 1500u), -1);
    }
    double room_cap_ns = (now_ns() - tc0) / (double)CAP_ITERS;

    uint64_t batch20[20];
    for (int i = 0; i < 20; i++) batch20[i] = 0x10000ULL + (uint64_t)(i * 73);
    const uint32_t MATCH_ITERS = 200000;
    double tm0 = now_ns();
    for (uint32_t i = 0; i < MATCH_ITERS; i++) {
        batch20[0] = 0x10000ULL + (i % 1500u);
        sink += (uint32_t)sh_lobby_check_match_cap(lobby, batch20, 20);
    }
    double match_cap_ns = (now_ns() - tm0) / (double)MATCH_ITERS;

    const uint32_t BOT_ITERS = 1000000;
    double tb0 = now_ns();
    for (uint32_t i = 0; i < BOT_ITERS; i++) {
        sink += (uint32_t)sh_lobby_check_bot_cap(lobby, ridxs[2000u + (i % 1000u)]);
    }
    double bot_cap_ns = (now_ns() - tb0) / (double)BOT_ITERS;

    printf("  check_room_cap:  %7.1f ns/op  (%6.2f M ops/s)\n", room_cap_ns, 1e3 / room_cap_ns);
    printf("  check_match_cap(20p): %5.1f ns/op  (%6.2f M ops/s)\n", match_cap_ns, 1e3 / match_cap_ns);
    printf("  check_bot_cap:   %7.1f ns/op  (%6.2f M ops/s)\n", bot_cap_ns, 1e3 / bot_cap_ns);

    /* 2. room.list latency (dirty rebuild vs cached JSON hit) */
    char *json_buf = (char *)malloc(65536);
    const uint32_t LIST_DIRTY_ITERS = 2000;
    double ld0 = now_ns();
    for (uint32_t i = 0; i < LIST_DIRTY_ITERS; i++) {
        /* Flip one listed room dirty by toggling queued */
        sh_lobby_set_queued(lobby, ridxs[2000], (i & 1u) != 0u);
        sink += (uint32_t)sh_lobby_emit_room_list_json(lobby, json_buf, 65536);
    }
    double list_dirty_us = ((now_ns() - ld0) / (double)LIST_DIRTY_ITERS) * 1e-3;

    const uint32_t LIST_CACHED_ITERS = 100000;
    double lc0 = now_ns();
    for (uint32_t i = 0; i < LIST_CACHED_ITERS; i++) {
        sink += (uint32_t)sh_lobby_emit_room_list_json(lobby, json_buf, 65536);
    }
    double list_cached_ns = (now_ns() - lc0) / (double)LIST_CACHED_ITERS;

    printf("  room.list JSON (dirty rebuild, 300 listed): %6.2f us\n", list_dirty_us);
    printf("  room.list JSON (clean cached memcpy):       %6.1f ns (len=%d B)\n",
           list_cached_ns, sh_lobby_emit_room_list_json(lobby, json_buf, 65536));

    /* 3. Presence 1 Hz lobby-only slice & JSON emitters */
    int32_t slice_out[SH_PRESENCE_SLICE];
    const uint32_t PRES_ITERS = 20000;
    uint32_t total_sliced = 0;
    double tp0 = now_ns();
    for (uint32_t i = 0; i < PRES_ITERS; i++) {
        uint32_t cursor = 0;
        uint32_t got;
        while ((got = sh_lobby_collect_presence_slice(lobby, 2000000 + (int64_t)i,
                                                      SH_PRESENCE_LOBBY_ONLY, &cursor,
                                                      slice_out, SH_PRESENCE_SLICE)) > 0u) {
            total_sliced += got;
        }
    }
    double pres_full_us = ((now_ns() - tp0) / (double)PRES_ITERS) * 1e-3;

    char state_buf[8192];
    const uint32_t JSON_ITERS = 100000;
    double tj0 = now_ns();
    for (uint32_t i = 0; i < JSON_ITERS; i++) {
        sink += (uint32_t)sh_lobby_emit_room_state_json(lobby, ridxs[2001], 2000000, state_buf, sizeof(state_buf));
    }
    double state_json_ns = (now_ns() - tj0) / (double)JSON_ITERS;

    printf("  presence 1Hz lobby-only full pass (%u lobby / 8000 in-match skipped): %6.2f us\n",
           total_sliced / PRES_ITERS, pres_full_us);
    printf("  room.state JSON emit:                       %6.1f ns\n", state_json_ns);

    (void)sink;
    free(json_buf);
    free(sidxs);
    free(ridxs);
    sh_lobby_destroy(lobby);
}

static void bench_matchmaking_2000p(void) {
    printf("\n--- Matchmaking 2,000-Player Multi-Capacity & Party pumpPools() ---\n");
    const uint32_t TRIALS = 100;
    double total_join_ns = 0.0;
    double total_pump_ns = 0.0;
    uint64_t total_offers = 0;
    uint64_t total_matched_players = 0;

    for (uint32_t t = 0; t < TRIALS; t++) {
        ShMatchmaker *mm = sh_mm_create(NULL);
        ShLobbyErr err = SH_LOBBY_OK;
        uint32_t sid = 1;
        uint32_t players = 0;
        uint64_t rng = 0x123456789ABCDEF0ULL ^ ((uint64_t)t * 0x9e3779b97f4a7c15ULL);

        double tj0 = now_ns();
        while (players < 2000u) {
            rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
            uint32_t r = (uint32_t)(rng >> 32);
            ShMmJoinReq req;
            memset(&req, 0, sizeof(req));
            req.matchmaking_ver = 2;
            req.version_hash = (r & 7u) == 0u ? 1u : 0u;
            req.enemy_hp_mul_x100 = 100;
            req.enemy_atk_mul_x100 = 100;

            if ((r % 5u) == 0u && players + 4u <= 2000u) {
                /* Room party of size 2..4 */
                uint8_t sz = (uint8_t)(2u + (r % 3u));
                uint8_t cap = ((r >> 4) & 3u) == 0u ? 20u : ((r >> 4) & 3u) == 1u ? 12u : ((r >> 4) & 3u) == 2u ? 8u : 4u;
                req.is_room_party = 1;
                req.room_code_key = 0x41414141u + (sid & 0x0F0F0Fu);
                req.member_count = sz;
                for (uint8_t k = 0; k < sz; k++) req.member_session_ids[k] = sid++;
                req.cap_count = 1;
                req.caps[0] = cap;
                req.diff_count = 1;
                req.diffs[0] = (uint8_t)((r >> 8) % SH_DIFF_COUNT);
                req.exp_flags = ((r >> 12) & 3u) == 0u ? SH_EXP_REVIVAL : 0u;
                players += sz;
            } else {
                /* Multi-capacity, multi-difficulty lone ticket */
                req.member_count = 1;
                req.member_session_ids[0] = sid++;
                req.rules_mask = ((r >> 16) % 10u == 0u) ? SH_RULE_STANDARD
                               : ((r >> 16) % 10u == 1u) ? SH_RULE_EXPERIMENTAL
                               : SH_RULE_WILDCARD_MASK;
                uint8_t c_mode = (uint8_t)((r >> 20) % 4u);
                if (c_mode == 0u) {
                    req.cap_count = 5;
                    req.caps[0] = 4; req.caps[1] = 8; req.caps[2] = 12; req.caps[3] = 16; req.caps[4] = 20;
                } else if (c_mode == 1u) {
                    req.cap_count = 3;
                    req.caps[0] = 4; req.caps[1] = 8; req.caps[2] = 12;
                } else if (c_mode == 2u) {
                    req.cap_count = 2;
                    req.caps[0] = 4; req.caps[1] = 8;
                } else {
                    req.cap_count = 1;
                    req.caps[0] = 4;
                }
                req.diff_count = (uint8_t)(1u + ((r >> 24) % 2u));
                req.diffs[0] = (uint8_t)((r >> 8) % SH_DIFF_COUNT);
                if (req.diff_count > 1u) req.diffs[1] = (uint8_t)((req.diffs[0] + 1u) % SH_DIFF_COUNT);
                players += 1u;
            }
            sh_mm_join(mm, &req, 1000000 + (int64_t)players, &err);
        }
        total_join_ns += (now_ns() - tj0);

        int32_t offers[512];
        double tp0 = now_ns();
        uint32_t oc = sh_mm_pump_pools(mm, 1005000, offers, 512);
        total_pump_ns += (now_ns() - tp0);
        total_offers += oc;
        for (uint32_t k = 0; k < oc && k < 512u; k++) {
            const ShMmOffer *o = sh_mm_get_offer(mm, offers[k]);
            if (o) total_matched_players += o->required;
        }
        sh_mm_destroy(mm);
    }

    double avg_join_us = (total_join_ns / (double)TRIALS) * 1e-3;
    double avg_pump_us = (total_pump_ns / (double)TRIALS) * 1e-3;
    printf("  2,000-player join total:  %7.2f us (%.1f ns/player)\n", avg_join_us, (avg_join_us * 1e3) / 2000.0);
    printf("  2,000-player pumpPools(): %7.2f us (%.0f full pumps/s)\n", avg_pump_us, 1e6 / avg_pump_us);
    printf("  Avg offers formed/pump:   %7.1f (avg %.1f players matched)\n",
           (double)total_offers / (double)TRIALS, (double)total_matched_players / (double)TRIALS);
}

static void bench_cluster_dir(void) {
    printf("\n--- Cluster Directory Placement (32 Nodes) ---\n");
    ShClusterDir *dir = sh_cdir_create(NULL);
    uint32_t vers[2] = { 101u, 102u };
    for (int i = 0; i < 32; i++) {
        char nid[32];
        snprintf(nid, sizeof(nid), "node-%02d", i);
        ShClusterNodeReg reg = { .node_id = nid, .generation = "g1", .build = "b1", .protocol = 1, .capacity = 500 };
        sh_cdir_register(dir, &reg, 1000);
        ShClusterHeartbeat hb = { .generation = "g1", .ready = true, .matches = (uint32_t)(i % 5),
                                  .versions = vers, .version_count = 2, .version_host_limit = 2 };
        sh_cdir_heartbeat(dir, nid, &hb, 1000);
    }

    const uint32_t ITERS = 50000;
    double t0 = now_ns();
    for (uint32_t i = 0; i < ITERS; i++) {
        char aid[32];
        snprintf(aid, sizeof(aid), "a%u", i);
        uint32_t sids[4] = { 1, 2, 3, 4 };
        ShClusterPrepareReq req = {
            .assignment_id = aid,
            .room_code_key = 0x41414141u + (i & 0x7u),
            .build = "b1",
            .protocol = 1,
            .mode = SH_ROOM_COOP,
            .capacity = 4,
            .version_hash = (i & 3u) == 0u ? 101u : 0u,
            .session_ids = sids,
            .session_count = 4
        };
        ShClusterAssignment view;
        sh_cdir_prepare(dir, &req, 2000, &view);
        sh_cdir_commit(dir, aid, 2001, &view);
        sh_cdir_release(dir, aid, 2002);
        if ((i & 1023u) == 1023u) sh_cdir_sweep(dir, 2002 + SH_CDIR_TOMBSTONE_MS + 1);
    }
    double dt_ns = (now_ns() - t0) / (double)ITERS;
    printf("  prepare+commit+release cycle: %7.1f ns/op (%6.2f M cycles/s)\n", dt_ns, 1e3 / dt_ns);
    sh_cdir_destroy(dir);
}

int main(void) {
    printf("=== Stronghold sh_lobby / ShMatchmaker / ShClusterDir Benchmark ===\n");
    printf("Struct sizes: ShSession=%zu B | ShSeat=%zu B | ShRoom=%zu B | ShMmParty=%zu B | ShMmOffer=%zu B | ShClusterAssignment=%zu B\n\n",
           sizeof(ShSession), sizeof(ShSeat), sizeof(ShRoom),
           sizeof(ShMmParty), sizeof(ShMmOffer), sizeof(ShClusterAssignment));
    bench_lobby_scale();
    bench_matchmaking_2000p();
    bench_cluster_dir();
    return 0;
}
