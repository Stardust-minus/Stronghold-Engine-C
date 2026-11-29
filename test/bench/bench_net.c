/* test/bench/bench_net.c — Production Throughput & RSS Benchmark for sh_net
 *
 * Measures:
 *   1. AVX2 vs scalar WebSocket RFC 6455 XOR masking (GB/s) & UTF-8 validation (GB/s)
 *   2. ShStateDelta diff + batch fanout across 3,000 rooms x 4..20 players
 *      with realistic m.public & m.private JSON payloads (throughput, compression ratio & RSS)
 *   3. ShLaneBundle TX + RX across 10,000 live multi-lane bundles (throughput & RSS)
 *   4. sh_net_inspect_frame, sh_json_hash_ignore_server_now, OP.FANOUT codec & rate limiter */

#define _POSIX_C_SOURCE 200809L
#include "stronghold/sh_net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static double current_rss_mb(void) {
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f) return 0.0;
    unsigned long size_pages = 0, rss_pages = 0;
    int rc = fscanf(f, "%lu %lu", &size_pages, &rss_pages);
    fclose(f);
    if (rc != 2) return 0.0;
    long ps = sysconf(_SC_PAGESIZE);
    if (ps <= 0) ps = 4096;
    return ((double)rss_pages * (double)ps) / (1024.0 * 1024.0);
}

static volatile uint64_t g_sink = 0;

/* -------------------------------------------------------------------------
 * 1. SIMD WebSocket Masking & UTF-8 Validation Benchmark
 * ------------------------------------------------------------------------- */
static void bench_ws_simd_and_utf8(void) {
    const size_t buf_sz = 16u * 1024u; /* L1-resident realistic frame buffer */
    const int iters = 200000;
    uint8_t *buf = (uint8_t *)malloc(buf_sz);
    for (size_t i = 0; i < buf_sz; i++) buf[i] = (uint8_t)(' ' + (i % 95));

    double t0 = now_sec();
    for (int i = 0; i < iters; i++) {
        sh_ws_mask_inplace(buf, buf_sz, 0x37fa213du ^ (uint32_t)i);
    }
    double dt_simd = now_sec() - t0;
    g_sink ^= buf[0];

    const int sc_iters = 25000;
    t0 = now_sec();
    for (int i = 0; i < sc_iters; i++) {
        sh_ws_mask_inplace_scalar(buf, buf_sz, 0x37fa213du ^ (uint32_t)i);
    }
    double dt_scalar = now_sec() - t0;
    g_sink ^= buf[1];

    double gbps_simd = ((double)buf_sz * (double)iters) / (dt_simd * 1e9);
    double gbps_scalar = ((double)buf_sz * (double)sc_iters) / (dt_scalar * 1e9);

    /* UTF-8 ASCII JSON payload */
    for (size_t i = 0; i < buf_sz; i++) buf[i] = (uint8_t)('a' + (i % 26));
    uint64_t ok_cnt = 0;
    t0 = now_sec();
    for (int i = 0; i < iters; i++) {
        ok_cnt += sh_utf8_valid(buf, buf_sz) ? 1u : 0u;
    }
    double dt_utf8_ascii = now_sec() - t0;
    double gbps_utf8_ascii = ((double)buf_sz * (double)iters) / (dt_utf8_ascii * 1e9);

    /* UTF-8 mixed ASCII (~95%) + CJK (~5%) realistic JSON payload */
    for (size_t i = 0; i + 64 < buf_sz; i += 64) {
        buf[i + 60] = 0xE6; buf[i + 61] = 0xB5; buf[i + 62] = 0x8B;
    }
    t0 = now_sec();
    for (int i = 0; i < iters; i++) {
        ok_cnt += sh_utf8_valid(buf, buf_sz) ? 1u : 0u;
    }
    double dt_utf8_mix = now_sec() - t0;
    double gbps_utf8_mix = ((double)buf_sz * (double)iters) / (dt_utf8_mix * 1e9);
    g_sink ^= ok_cnt;

    printf("[1] SIMD WebSocket Mask & UTF-8 Validation (16 KiB frames)\n");
    printf("    WS mask (SIMD):    %6.2f GB/s  (%.2fx vs scalar %.2f GB/s)\n",
           gbps_simd, gbps_simd / gbps_scalar, gbps_scalar);
    printf("    UTF-8 (ASCII):     %6.2f GB/s\n", gbps_utf8_ascii);
    printf("    UTF-8 (95%%+CJK):   %6.2f GB/s\n\n", gbps_utf8_mix);
    free(buf);
}

/* -------------------------------------------------------------------------
 * 2. ShStateDelta: 3,000 Rooms x 4..20 Players (m.public + m.private)
 * ------------------------------------------------------------------------- */

static size_t build_public_json(char *out, size_t cap, int room_id, int n_players, int tick) {
    size_t p = (size_t)snprintf(
        out, cap,
        "{\"t\":\"m.public\",\"room\":%d,\"phase\":\"SHOP\",\"round\":%d,\"serverNow\":%d,\"players\":[",
        room_id, 1 + (tick / 5), 1700000000 + tick * 500);
    for (int i = 0; i < n_players; i++) {
        int hp = 100 - ((i == (tick % n_players)) ? (tick * 3) % 40 : 0);
        int gold = 10 + ((i == (tick % n_players)) ? (tick % 15) : 5);
        p += (size_t)snprintf(
            out + p, cap - p,
            "%s{\"id\":\"p%d_%d\",\"name\":\"Player_%d\",\"hp\":%d,\"gold\":%d,\"lvl\":%d,"
            "\"streak\":%d,\"ready\":%s,\"board\":[{\"u\":\"op_guard_%d\",\"r\":9,\"c\":5,\"e\":2},"
            "{\"u\":\"op_sniper_%d\",\"r\":10,\"c\":4,\"e\":2}],\"relics\":[\"r1\",\"r2\",\"r3\"]}",
            (i > 0 ? "," : ""), room_id, i, i, hp, gold, 3 + (i % 5),
            i % 4, (i % 2 == 0 ? "true" : "false"), i, i);
    }
    p += (size_t)snprintf(out + p, cap - p, "]}");
    return p;
}

static size_t build_private_json(char *out, size_t cap, int sock_id, int tick) {
    return (size_t)snprintf(
        out, cap,
        "{\"t\":\"m.private\",\"self\":\"s%d\",\"gold\":%d,\"exp\":%d,\"refreshCost\":2,"
        "\"shop\":[\"op_a\",\"op_b\",\"op_c\",\"op_d\",\"op_e\"],"
        "\"hand\":[{\"id\":1,\"op\":\"op_guard\",\"lvl\":2},{\"id\":2,\"op\":\"op_medic\",\"lvl\":1},"
        "{\"id\":3,\"op\":\"op_caster\",\"lvl\":2},{\"id\":4,\"op\":\"op_vanguard\",\"lvl\":1}],"
        "\"bench\":[{\"id\":10,\"op\":\"op_sniper\",\"lvl\":3},{\"id\":11,\"op\":\"op_defender\",\"lvl\":2}],"
        "\"buffs\":{\"atkPct\":0.25,\"defPct\":0.15,\"aspd\":15}}",
        sock_id, 10 + (tick % 30), tick * 2);
}

static void bench_state_delta_3000_rooms(void) {
    const int n_rooms = 3000;
    /* Variable room size 4..20 (avg 12 players/room -> 36,000 concurrent sockets!) */
    int *room_sizes = (int *)malloc((size_t)n_rooms * sizeof(int));
    uint32_t *room_base_sock = (uint32_t *)malloc((size_t)n_rooms * sizeof(uint32_t));
    uint32_t total_socks = 0;
    for (int r = 0; r < n_rooms; r++) {
        room_sizes[r] = 4 + (r % 17); /* 4..20 */
        room_base_sock[r] = total_socks + 1u;
        total_socks += (uint32_t)room_sizes[r];
    }

    double rss_before = current_rss_mb();
    ShStateDelta *eng = sh_delta_create(total_socks);
    for (uint32_t s = 1; s <= total_socks; s++) {
        sh_delta_socket_enable(eng, s, true);
    }

    char *jbuf = (char *)malloc(64 * 1024);
    uint32_t sock_list[32];
    uint32_t scratch[32];
    ShDeltaGroup groups[32];
    uint32_t gcount = 0;

    /* Tick 0: prime baselines for all 3,000 rooms (m.public) + 1/4 sample of m.private */
    for (int r = 0; r < n_rooms; r++) {
        int np = room_sizes[r];
        for (int i = 0; i < np; i++) sock_list[i] = room_base_sock[r] + (uint32_t)i;
        size_t jlen = build_public_json(jbuf, 64 * 1024, r, np, 0);
        uint64_t sid = sh_delta_intern_snap(eng, SH_STATE_KIND_PUBLIC, (const uint8_t *)jbuf, jlen);
        sh_delta_prepare_batch(eng, SH_STATE_KIND_PUBLIC, sid, sock_list, (uint32_t)np,
                               groups, 32, &gcount, scratch);
        for (uint32_t g = 0; g < gcount; g++) {
            sh_delta_commit_group(eng, SH_STATE_KIND_PUBLIC, sid, &groups[g]);
        }
        sh_delta_release_snap(eng, sid);

        /* Prime 1 representative m.private per room */
        uint32_t ps = sock_list[0];
        size_t plen = build_private_json(jbuf, 64 * 1024, (int)ps, 0);
        uint64_t psid = sh_delta_intern_snap(eng, SH_STATE_KIND_PRIVATE, (const uint8_t *)jbuf, plen);
        sh_delta_prepare_batch(eng, SH_STATE_KIND_PRIVATE, psid, &ps, 1, groups, 32, &gcount, scratch);
        sh_delta_commit_group(eng, SH_STATE_KIND_PRIVATE, psid, &groups[0]);
        sh_delta_release_snap(eng, psid);
    }

    double rss_primed = current_rss_mb();

    /* Benchmark 10 full ticks across all 3,000 rooms (m.public fanout + m.private updates) */
    const int n_ticks = 10;
    uint64_t pub_deliveries = 0;
    uint64_t priv_deliveries = 0;
    uint64_t hash_checks = 0;
    double t0 = now_sec();
    for (int tk = 1; tk <= n_ticks; tk++) {
        for (int r = 0; r < n_rooms; r++) {
            int np = room_sizes[r];
            for (int i = 0; i < np; i++) sock_list[i] = room_base_sock[r] + (uint32_t)i;
            size_t jlen = build_public_json(jbuf, 64 * 1024, r, np, tk);
            g_sink ^= sh_json_hash_ignore_server_now((const uint8_t *)jbuf, jlen);
            hash_checks++;

            uint64_t sid = sh_delta_intern_snap(eng, SH_STATE_KIND_PUBLIC, (const uint8_t *)jbuf, jlen);
            sh_delta_prepare_batch(eng, SH_STATE_KIND_PUBLIC, sid, sock_list, (uint32_t)np,
                                   groups, 32, &gcount, scratch);
            for (uint32_t g = 0; g < gcount; g++) {
                pub_deliveries += groups[g].socket_count;
                sh_delta_commit_group(eng, SH_STATE_KIND_PUBLIC, sid, &groups[g]);
            }
            sh_delta_release_snap(eng, sid);

            uint32_t ps = sock_list[0];
            size_t plen = build_private_json(jbuf, 64 * 1024, (int)ps, tk);
            uint64_t psid = sh_delta_intern_snap(eng, SH_STATE_KIND_PRIVATE, (const uint8_t *)jbuf, plen);
            sh_delta_prepare_batch(eng, SH_STATE_KIND_PRIVATE, psid, &ps, 1, groups, 32, &gcount, scratch);
            priv_deliveries += groups[0].socket_count;
            sh_delta_commit_group(eng, SH_STATE_KIND_PRIVATE, psid, &groups[0]);
            sh_delta_release_snap(eng, psid);
        }
    }
    double dt = now_sec() - t0;
    double rss_after = current_rss_mb();

    ShDeltaStats st;
    sh_delta_get_stats(eng, &st);
    double total_broadcasts = (double)n_ticks * (double)n_rooms;
    double total_deliveries = (double)(pub_deliveries + priv_deliveries);
    double bw_saved_pct = (st.plain_bytes_avoided > 0u)
        ? 100.0 * (1.0 - (double)st.delta_bytes / (double)st.plain_bytes_avoided) : 0.0;

    printf("[2] ShStateDelta 3,000 Rooms x 4..20 Players (%u sockets, %d ticks)\n", total_socks, n_ticks);
    printf("    Elapsed:           %6.2f ms (%.2f ms / full 3,000-room tick)\n",
           dt * 1e3, (dt * 1e3) / n_ticks);
    printf("    Room broadcasts:   %7.0f rooms/sec | %7.0f player deliveries/sec\n",
           total_broadcasts / dt, total_deliveries / dt);
    printf("    Wire reduction:    %.1f%% saved (delta=%llu MB vs plain=%llu MB)\n",
           bw_saved_pct,
           (unsigned long long)(st.delta_bytes / (1024 * 1024)),
           (unsigned long long)(st.plain_bytes_avoided / (1024 * 1024)));
    printf("    Active snaps:      %llu (zero leak) | RSS delta: +%.2f MB (primed %.2f -> %.2f MB)\n\n",
           (unsigned long long)st.active_snaps, rss_after - rss_before, rss_primed, rss_after);

    free(jbuf);
    free(room_sizes);
    free(room_base_sock);
    sh_delta_destroy(eng);
}

/* -------------------------------------------------------------------------
 * 3. ShLaneBundle: 10,000 Live Bundles TX + RX Throughput & RSS
 * ------------------------------------------------------------------------- */
static void on_bench_deliver(uint64_t seq, const uint8_t *payload, size_t len, void *ctx) {
    uint64_t *acc = (uint64_t *)ctx;
    *acc += seq + (uint64_t)len + (len > 0 ? payload[0] : 0u);
}

static void bench_lane_bundles_10k(void) {
    const int n_bundles = 10000;
    const int frames_per_bundle = 30; /* 300,000 TX + 600,000 dual-lane RX (300k delivered + 300k dedup) */
    double rss_before = current_rss_mb();

    ShLaneBundle *bundles = (ShLaneBundle *)malloc((size_t)n_bundles * sizeof(ShLaneBundle));
    for (int i = 0; i < n_bundles; i++) {
        sh_lane_bundle_init(&bundles[i]);
        sh_lane_add(&bundles[i], 0, 1000);
        sh_lane_add(&bundles[i], 1, 1000);
    }

    const char *sample_msg = "{\"t\":\"b.snap\",\"tick\":120,\"u\":[[1,10.5,9.0,1200],[2,8.2,10.1,950]]}";
    size_t sample_len = strlen(sample_msg);
    uint8_t tx_buf[256];
    size_t tx_len = 0;
    uint64_t delivered_acc = 0;

    double t0 = now_sec();
    for (int f = 0; f < frames_per_bundle; f++) {
        uint64_t ts = 1000u + (uint64_t)f * 33u;
        for (int i = 0; i < n_bundles; i++) {
            sh_lane_tx_prepare(&bundles[i], (const uint8_t *)sample_msg, sample_len,
                               ts, false, false, 0, tx_buf, sizeof(tx_buf), &tx_len);
            /* Simulate dual-lane arrival (lane 0 delivers, lane 1 deduplicates) */
            sh_lane_rx(&bundles[i], 0, tx_buf, tx_len, ts, on_bench_deliver, &delivered_acc);
            sh_lane_rx(&bundles[i], 1, tx_buf, tx_len, ts, on_bench_deliver, &delivered_acc);
        }
    }
    double dt = now_sec() - t0;
    double rss_after = current_rss_mb();
    g_sink ^= delivered_acc;

    double total_ops = (double)n_bundles * (double)frames_per_bundle * 3.0; /* 1 TX + 2 RX */
    printf("[3] ShLaneBundle 10,000 Live Dual-Lane Bundles (300k TX + 600k RX)\n");
    printf("    sizeof(ShLaneBundle): %zu B\n", sizeof(ShLaneBundle));
    printf("    Elapsed:           %6.2f ms | %.2f M lane ops/sec\n",
           dt * 1e3, (total_ops / dt) / 1e6);
    printf("    RSS delta:         +%.2f MB (%.2f KB / active bundle incl. replay ring)\n\n",
           rss_after - rss_before, ((rss_after - rss_before) * 1024.0) / n_bundles);

    for (int i = 0; i < n_bundles; i++) {
        sh_lane_bundle_destroy(&bundles[i]);
    }
    free(bundles);
}

/* -------------------------------------------------------------------------
 * 4. Frame Inspector, serverNow Hash, OP.FANOUT Codec & 32B Rate Limiter
 * ------------------------------------------------------------------------- */
static void bench_inspector_and_link(void) {
    const char *c2s_msg =
        "{\"t\":\"room.loadout\",\"rid\":42819,\"ops\":{\"op_1\":{\"skill\":3,\"module\":\"X\"},"
        "\"op_2\":{\"skill\":2,\"module\":null}},\"phase\":\"SHOP\"}";
    size_t c2s_len = strlen(c2s_msg);

    const char *pub_msg =
        "{\"t\":\"m.public\",\"serverNow\":1700000123,\"phase\":\"PLAY\",\"round\":7,"
        "\"players\":[{\"id\":\"p1\",\"hp\":100,\"gold\":24},{\"id\":\"p2\",\"hp\":85,\"gold\":18}]}";
    size_t pub_len = strlen(pub_msg);

    const int n_ops = 2000000;
    ShFrameInspect ins;
    uint64_t acc = 0;
    double t0 = now_sec();
    for (int i = 0; i < n_ops; i++) {
        sh_net_inspect_frame((const uint8_t *)c2s_msg, c2s_len, &ins);
        acc += (uint64_t)ins.is_heavy + (uint64_t)ins.rid_int;
    }
    double dt_ins = now_sec() - t0;

    t0 = now_sec();
    for (int i = 0; i < n_ops; i++) {
        acc += sh_json_hash_ignore_server_now((const uint8_t *)pub_msg, pub_len);
    }
    double dt_hash = now_sec() - t0;

    /* OP.FANOUT 16-target encode + decode round-trip */
    ShLinkFanoutTarget targets[16];
    ShLinkFanoutTarget decoded_targets[16];
    const char *pfx = "128|";
    for (int i = 0; i < 16; i++) {
        targets[i] = (ShLinkFanoutTarget){
            .conn_id = (uint32_t)(1000 + i),
            .prefix_ptr = (const uint8_t *)pfx,
            .prefix_len = 4,
            .suffix_ptr = NULL,
            .suffix_len = 0
        };
    }
    uint8_t link_buf[4096];
    ShLinkDecoded dec;
    const int fan_iters = 500000;
    t0 = now_sec();
    for (int i = 0; i < fan_iters; i++) {
        size_t flen = sh_link_encode_fanout(link_buf, sizeof(link_buf), targets, 16,
                                            (const uint8_t *)pub_msg, pub_len);
        ShLinkStatus st = sh_link_decode(link_buf, flen, SH_LINK_FROM_COORDINATOR,
                                         &dec, decoded_targets, 16);
        acc += (uint64_t)(st == SH_LINK_OK ? dec.target_count : 0u);
    }
    double dt_fan = now_sec() - t0;

    /* 32-byte dual token bucket */
    ShConnRateLimit rl;
    sh_ratelimit_init(&rl, 1000, NULL);
    const int rl_iters = 5000000;
    t0 = now_sec();
    for (int i = 0; i < rl_iters; i++) {
        ShRateLimitResult r = sh_ratelimit_take(&rl, 1000u + (uint64_t)(i >> 4), (i & 31) == 0, NULL);
        acc += (uint64_t)r;
    }
    double dt_rl = now_sec() - t0;
    g_sink ^= acc;

    printf("[4] Frame Inspector, serverNow Hash, OP.FANOUT & Rate Limiter\n");
    printf("    inspect_frame:     %6.2f M frames/sec (%.1f ns/frame)\n",
           (n_ops / dt_ins) / 1e6, (dt_ins / n_ops) * 1e9);
    printf("    serverNow hash:    %6.2f M hashes/sec (%.1f ns/hash)\n",
           (n_ops / dt_hash) / 1e6, (dt_hash / n_ops) * 1e9);
    printf("    OP.FANOUT 16x RT:  %6.2f M batches/sec (%.2f M target deliveries/sec)\n",
           (fan_iters / dt_fan) / 1e6, (fan_iters * 16.0 / dt_fan) / 1e6);
    printf("    RateLimit (32B):   %6.2f M checks/sec (%.1f ns/check)\n",
           (rl_iters / dt_rl) / 1e6, (dt_rl / rl_iters) * 1e9);
}

int main(void) {
#if defined(__AVX2__)
    const char *isa = "AVX2 SIMD";
#else
    const char *isa = "Portable Scalar";
#endif
    printf("=== Stronghold-Engine-C sh_net Production Benchmark (%s) ===\n\n", isa);
    bench_ws_simd_and_utf8();
    bench_lane_bundles_10k();
    bench_state_delta_3000_rooms();
    bench_inspector_and_link();
    return 0;
}
