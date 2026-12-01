/* test/c/test_net.c — Comprehensive C23 unit & wire-parity tests for sh_net */

#include "stronghold/sh_net.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_tests_passed = 0;

#define RUN_TEST(fn) do { \
    fn(); \
    g_tests_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

/* =========================================================================
 * A. WebSocket RFC 6455 Codec + UTF-8 Validation Tests
 * ========================================================================= */

static void test_ws_mask_avx2_vs_scalar(void) {
    /* RFC 6455 section 5.7 masked "Hello" vector */
    uint8_t rfc_buf[5] = { 0x7f, 0x9f, 0x4d, 0x51, 0x58 };
    sh_ws_mask_inplace(rfc_buf, 5, 0x37fa213du);
    assert(memcmp(rfc_buf, "Hello", 5) == 0);
    sh_ws_mask_inplace(rfc_buf, 5, 0x37fa213du);
    assert(rfc_buf[0] == 0x7f && rfc_buf[4] == 0x58);

    /* Exhaustive lengths 0..517 + unaligned offsets 0..31 */
    uint8_t raw[600];
    uint8_t a[600];
    uint8_t b[600];
    for (size_t i = 0; i < sizeof(raw); i++) {
        raw[i] = (uint8_t)((i * 131u + 17u) & 0xFFu);
    }
    const uint32_t keys[4] = { 0x00000000u, 0x37fa213du, 0xdeadbeefu, 0x01020304u };
    for (int k = 0; k < 4; k++) {
        for (size_t off = 0; off < 32; off += 3) {
            for (size_t len = 0; len <= 517; len = (len < 160 ? len + 1 : len + 17)) {
                memcpy(a, raw, sizeof(raw));
                memcpy(b, raw, sizeof(raw));
                sh_ws_mask_inplace(a + off, len, keys[k]);
                sh_ws_mask_inplace_scalar(b + off, len, keys[k]);
                assert(memcmp(a, b, sizeof(raw)) == 0);
                /* Round-trip unmasking */
                sh_ws_mask_inplace(a + off, len, keys[k]);
                assert(memcmp(a, raw, sizeof(raw)) == 0);
            }
        }
    }
}

static void test_ws_framing_rfc6455(void) {
    uint8_t buf[70000];
    ShWsFrame f;

    /* 1. Short payload (<126 bytes), RSV1 compressed flag */
    const uint8_t msg[] = "{\"t\":\"m.public\",\"phase\":\"PLAY\"}";
    size_t n = sh_ws_frame_encode(buf, sizeof(buf), SH_WS_OP_TEXT, true, true, msg, sizeof(msg) - 1);
    assert(n == 2 + sizeof(msg) - 1);
    assert(sh_ws_parse_frame(buf, 1, 65536, &f) == SH_WS_NEED_MORE);
    assert(sh_ws_parse_frame(buf, n - 1, 65536, &f) == SH_WS_NEED_MORE);
    assert(sh_ws_parse_frame(buf, n, 65536, &f) == SH_WS_OK);
    assert(f.fin == true && f.rsv == SH_WS_RSV1_BIT && f.opcode == SH_WS_OP_TEXT);
    assert(!f.masked && f.header_len == 2 && f.payload_len == sizeof(msg) - 1);
    assert(f.total_len == n && memcmp(f.payload_ptr, msg, sizeof(msg) - 1) == 0);

    /* 2. Medium payload (126..65535 bytes) masked */
    uint8_t med[300];
    for (size_t i = 0; i < sizeof(med); i++) med[i] = (uint8_t)('A' + (i % 26));
    n = sh_ws_frame_encode_masked(buf, sizeof(buf), SH_WS_OP_BIN, true, false, 0x11223344u, med, sizeof(med));
    assert(n == 4 + 4 + sizeof(med));
    assert(sh_ws_parse_frame(buf, 3, 65536, &f) == SH_WS_NEED_MORE);
    assert(sh_ws_parse_frame(buf, 7, 65536, &f) == SH_WS_NEED_MORE);
    assert(sh_ws_parse_frame(buf, n, 200, &f) == SH_WS_ERR_TOO_LARGE);
    assert(sh_ws_parse_frame(buf, n, 65536, &f) == SH_WS_OK);
    assert(f.masked && f.mask_key == 0x11223344u && f.header_len == 8 && f.payload_len == sizeof(med));
    uint8_t unmasked[300];
    memcpy(unmasked, f.payload_ptr, (size_t)f.payload_len);
    sh_ws_mask_inplace(unmasked, (size_t)f.payload_len, f.mask_key);
    assert(memcmp(unmasked, med, sizeof(med)) == 0);

    /* 3. Large payload (>=65536 bytes -> 10-byte header) */
    uint8_t *big = (uint8_t *)malloc(66000);
    assert(big != NULL);
    memset(big, 'x', 66000);
    n = sh_ws_frame_encode(buf, sizeof(buf), SH_WS_OP_TEXT, true, false, big, 66000);
    assert(n == 10 + 66000);
    assert(sh_ws_parse_frame(buf, n, 65536, &f) == SH_WS_ERR_TOO_LARGE);
    assert(sh_ws_parse_frame(buf, n, 100000, &f) == SH_WS_OK);
    assert(f.header_len == 10 && f.payload_len == 66000);
    free(big);

    /* 4. Protocol violations */
    uint8_t bad_rsv2[2] = { 0xA1, 0x00 }; /* RSV2 set */
    assert(sh_ws_parse_frame(bad_rsv2, 2, 1024, &f) == SH_WS_ERR_PROTO);
    uint8_t bad_op[2] = { 0x83, 0x00 }; /* reserved opcode 3 */
    assert(sh_ws_parse_frame(bad_op, 2, 1024, &f) == SH_WS_ERR_PROTO);
    uint8_t frag_ping[2] = { 0x09, 0x00 }; /* fragmented PING */
    assert(sh_ws_parse_frame(frag_ping, 2, 1024, &f) == SH_WS_ERR_PROTO);
    uint8_t big_ping[4] = { 0x89, 126, 0x00, 126 }; /* >125B control */
    assert(sh_ws_parse_frame(big_ping, 4, 1024, &f) == SH_WS_ERR_PROTO);
    uint8_t comp_close[2] = { 0xC8, 0x00 }; /* RSV1 on CLOSE */
    assert(sh_ws_parse_frame(comp_close, 2, 1024, &f) == SH_WS_ERR_PROTO);
    uint8_t nonmin16[4] = { 0x81, 126, 0x00, 100 }; /* non-minimal 16-bit len */
    assert(sh_ws_parse_frame(nonmin16, 4, 1024, &f) == SH_WS_ERR_PROTO);
    uint8_t msb64[10] = { 0x81, 127, 0x80, 0, 0, 0, 0, 1, 0, 0 }; /* MSB set */
    assert(sh_ws_parse_frame(msb64, 10, 0, &f) == SH_WS_ERR_PROTO);
}

static void test_utf8_validation(void) {
    /* Valid ASCII (short and >128 bytes for AVX2 64B loop) */
    char ascii[300];
    memset(ascii, 'a', sizeof(ascii));
    assert(sh_utf8_valid((const uint8_t *)ascii, sizeof(ascii)));
    assert(sh_utf8_valid_scalar((const uint8_t *)ascii, sizeof(ascii)));

    /* Valid 2-, 3-, 4-byte UTF-8 including boundaries & CJK/emoji */
    const uint8_t valid_mix[] =
        "hello world 012345678901234567890123456789012345678901234567890123456789 "
        "\xC2\x80\xDF\xBF"                 /* U+0080, U+07FF */
        "\xE0\xA0\x80\xED\x9F\xBF"         /* U+0800, U+D7FF */
        "\xEE\x80\x80\xEF\xBF\xBF"         /* U+E000, U+FFFF */
        "\xF0\x90\x80\x80\xF4\x8F\xBF\xBF" /* U+10000, U+10FFFF */
        "\xE6\xB5\x8B\xE8\xAF\x95";        /* CJK */
    assert(sh_utf8_valid(valid_mix, sizeof(valid_mix) - 1));
    assert(sh_utf8_valid_scalar(valid_mix, sizeof(valid_mix) - 1));

    /* Invalid cases: overlong, surrogates, >U+10FFFF, stray continuation, truncated */
    struct { const uint8_t bytes[8]; size_t len; } bad[] = {
        { { 0x80 }, 1 },                         /* stray continuation */
        { { 0xC0, 0xAF }, 2 },                   /* overlong '/' */
        { { 0xC1, 0xBF }, 2 },                   /* overlong U+007F */
        { { 0xE0, 0x9F, 0xBF }, 3 },             /* overlong 3-byte */
        { { 0xED, 0xA0, 0x80 }, 3 },             /* UTF-16 high surrogate U+D800 */
        { { 0xED, 0xBF, 0xBF }, 3 },             /* UTF-16 low surrogate U+DFFF */
        { { 0xF0, 0x8F, 0xBF, 0xBF }, 4 },       /* overlong 4-byte */
        { { 0xF4, 0x90, 0x80, 0x80 }, 4 },       /* U+110000 > max */
        { { 0xF5, 0x80, 0x80, 0x80 }, 4 },       /* invalid lead 0xF5 */
        { { 0xC2 }, 1 },                         /* truncated 2-byte */
        { { 0xE2, 0x82 }, 2 },                   /* truncated 3-byte */
        { { 0xF0, 0x9F, 0x98 }, 3 },             /* truncated 4-byte */
        { { 0xE2, 0x28, 0xA1 }, 3 },             /* bad continuation */
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        assert(!sh_utf8_valid(bad[i].bytes, bad[i].len));
        assert(!sh_utf8_valid_scalar(bad[i].bytes, bad[i].len));

        /* Also test embedded after 70 ASCII bytes (hits AVX2 fast-path first!) */
        uint8_t padded[96];
        memset(padded, 'Z', 70);
        memcpy(padded + 70, bad[i].bytes, bad[i].len);
        assert(!sh_utf8_valid(padded, 70 + bad[i].len));
        assert(!sh_utf8_valid_scalar(padded, 70 + bad[i].len));
    }
}

/* =========================================================================
 * B. wsLanes Ring-Buffer Merger & ReplayLog Tests
 * ========================================================================= */

typedef struct DeliveredLog {
    uint64_t seqs[2048];
    char     payloads[2048][32];
    size_t   count;
} DeliveredLog;

static void on_lane_deliver(uint64_t seq, const uint8_t *payload, size_t len, void *ctx) {
    DeliveredLog *log = (DeliveredLog *)ctx;
    assert(log->count < 2048);
    log->seqs[log->count] = seq;
    size_t cp = len < 31 ? len : 31;
    memcpy(log->payloads[log->count], payload, cp);
    log->payloads[log->count][cp] = '\0';
    log->count++;
}

typedef struct ReplayLogCap {
    uint64_t seqs[512];
    size_t   lens[512];
    uint32_t count;
} ReplayLogCap;

static void on_lane_replay(uint64_t seq, const uint8_t *frame, size_t len, uint32_t flags, void *ctx) {
    (void)flags;
    ReplayLogCap *cap = (ReplayLogCap *)ctx;
    assert(cap->count < 512);
    /* Verify replayed frame starts with `<seq>|` */
    uint64_t pseq = 0;
    const uint8_t *pp = NULL;
    size_t plen = 0;
    assert(sh_lane_split(frame, len, &pseq, &pp, &plen));
    assert(pseq == seq);
    cap->seqs[cap->count] = seq;
    cap->lens[cap->count] = len;
    cap->count++;
}

static void test_lane_split_and_ack(void) {
    uint64_t seq = 999;
    const uint8_t *p = NULL;
    size_t plen = 0;

    const char *s1 = "42|{\"t\":\"ping\"}";
    assert(sh_lane_split((const uint8_t *)s1, strlen(s1), &seq, &p, &plen));
    assert(seq == 42 && plen == 12 && memcmp(p, "{\"t\":\"ping\"}", 12) == 0);

    const char *s0 = "0|{\"ack\":7}";
    assert(sh_lane_split((const uint8_t *)s0, strlen(s0), &seq, &p, &plen));
    assert(seq == 0 && plen == 9);

    /* Invalid frames */
    assert(!sh_lane_split((const uint8_t *)"|abc", 4, &seq, &p, &plen));
    assert(!sh_lane_split((const uint8_t *)"12a|abc", 7, &seq, &p, &plen));
    assert(!sh_lane_split((const uint8_t *)"1234567890123456|x", 18, &seq, &p, &plen)); /* 16 digits > 15 */
    assert(!sh_lane_split((const uint8_t *)"12345", 5, &seq, &p, &plen));

    uint8_t ack[64];
    size_t alen = sh_lane_format_ack(ack, sizeof(ack), 12345);
    assert(alen == 15 && memcmp(ack, "0|{\"ack\":12345}", 15) == 0);
}

static void test_lane_tx_replay_ring(void) {
    ShLaneBundle b;
    sh_lane_bundle_init(&b);
    int l0 = sh_lane_add(&b, -1, 1000);
    assert(l0 == 0 && sh_lane_all_synced(&b));

    uint8_t out[4096];
    size_t olen = 0;

    /* Prepare 10 frames wrapped with RFC 6455 header */
    for (int i = 1; i <= 10; i++) {
        char payload[64];
        int n = snprintf(payload, sizeof(payload), "{\"i\":%d}", i);
        ShLaneStatus st = sh_lane_tx_prepare(&b, (const uint8_t *)payload, (size_t)n,
                                             1000 + (uint64_t)i * 100, true, false, 1,
                                             out, sizeof(out), &olen);
        assert(st == SH_LANE_OK);
        ShWsFrame f;
        assert(sh_ws_parse_frame(out, olen, 4096, &f) == SH_WS_OK);
        uint64_t seq = 0;
        const uint8_t *pp = NULL;
        size_t pplen = 0;
        assert(sh_lane_split(f.payload_ptr, (size_t)f.payload_len, &seq, &pp, &pplen));
        assert(seq == (uint64_t)i && pplen == (size_t)n && memcmp(pp, payload, (size_t)n) == 0);
    }

    /* Joining a second lane mid-stream starts desynced until replay + sync_all */
    int l1 = sh_lane_add(&b, -1, 2000);
    assert(l1 == 1 && !sh_lane_all_synced(&b));
    ReplayLogCap rcap;
    memset(&rcap, 0, sizeof(rcap));
    uint32_t cnt = sh_lane_replay_after(&b, 6, 2000, on_lane_replay, &rcap);
    assert(cnt == 4 && rcap.seqs[0] == 7 && rcap.seqs[3] == 10);
    sh_lane_sync_all(&b);
    assert(sh_lane_all_synced(&b));

    /* Test 128 KiB byte-budget eviction + circular wrap-around stability */
    uint8_t big_p[2000];
    memset(big_p, 'A', sizeof(big_p));
    for (int i = 0; i < 200; i++) {
        assert(sh_lane_tx_prepare(&b, big_p, sizeof(big_p), 2000 + (uint64_t)i * 10,
                                  false, false, 0, out, sizeof(out), &olen) == SH_LANE_OK);
        assert(b.replay.payload_bytes <= SH_LANE_REPLAY_BYTES);
    }
    memset(&rcap, 0, sizeof(rcap));
    cnt = sh_lane_replay_after(&b, 0, 4000, on_lane_replay, &rcap);
    /* 128 KiB (131072) / 2004 B/frame = 65 frames exact */
    assert(cnt == 65);
    assert(rcap.seqs[cnt - 1] == b.out_seq);

    /* Test 10,000 ms TTL eviction */
    memset(&rcap, 0, sizeof(rcap));
    cnt = sh_lane_replay_after(&b, 0, 20000, on_lane_replay, &rcap);
    assert(cnt == 0 && b.replay.ent_count == 0 && b.replay.payload_bytes == 0);

    sh_lane_bundle_destroy(&b);
}

static void test_lane_rx_merge_dedup_gap_backlog(void) {
    ShLaneBundle b;
    sh_lane_bundle_init(&b);
    int l0 = sh_lane_add(&b, 0, 100);
    int l1 = sh_lane_add(&b, 1, 100);
    assert(l0 == 0 && l1 == 1);

    DeliveredLog dlog;
    memset(&dlog, 0, sizeof(dlog));

    /* Control frame seq==0 is ignored */
    assert(sh_lane_rx(&b, l0, (const uint8_t *)"0|{\"ack\":0}", 11, 101, on_lane_deliver, &dlog) == SH_LANE_OK);
    assert(dlog.count == 0);

    /* Out-of-order: lane 1 brings seq 3 and seq 2 before seq 1 */
    assert(sh_lane_rx(&b, l1, (const uint8_t *)"2|two", 5, 102, on_lane_deliver, &dlog) == SH_LANE_OK);
    assert(sh_lane_rx(&b, l1, (const uint8_t *)"3|three", 7, 103, on_lane_deliver, &dlog) == SH_LANE_OK);
    assert(dlog.count == 0 && b.pending_count == 2);

    /* Lane 0 brings seq 1 -> drains 1, 2, 3 in exact order! */
    assert(sh_lane_rx(&b, l0, (const uint8_t *)"1|one", 5, 104, on_lane_deliver, &dlog) == SH_LANE_OK);
    assert(dlog.count == 3);
    assert(dlog.seqs[0] == 1 && strcmp(dlog.payloads[0], "one") == 0);
    assert(dlog.seqs[1] == 2 && strcmp(dlog.payloads[1], "two") == 0);
    assert(dlog.seqs[2] == 3 && strcmp(dlog.payloads[2], "three") == 0);
    assert(b.pending_count == 0 && b.merged_seq == 3);

    /* Lane 0 brings duplicates 2 and 3 -> dropped without re-delivery */
    assert(sh_lane_rx(&b, l0, (const uint8_t *)"2|two", 5, 105, on_lane_deliver, &dlog) == SH_LANE_OK);
    assert(sh_lane_rx(&b, l0, (const uint8_t *)"3|three", 7, 106, on_lane_deliver, &dlog) == SH_LANE_OK);
    assert(dlog.count == 3);

    /* Non-increasing seq on same lane -> SH_LANE_ERR_ORDER */
    assert(sh_lane_rx(&b, l0, (const uint8_t *)"3|dup", 5, 107, on_lane_deliver, &dlog) == SH_LANE_ERR_ORDER);

    /* Gap detection: lane 1 brings seq 5 (skipping 4), then lane 0 also skips to 5 -> GAP! */
    assert(sh_lane_rx(&b, l1, (const uint8_t *)"5|five", 6, 108, on_lane_deliver, &dlog) == SH_LANE_OK);
    assert(b.pending_count == 1);
    assert(sh_lane_rx(&b, l0, (const uint8_t *)"5|five", 6, 109, on_lane_deliver, &dlog) == SH_LANE_ERR_GAP);
    sh_lane_bundle_destroy(&b);

    /* Gap on lane removal: lane 0 holds 0 (could bring seq 1), lane 1 brings seq 2; removing lane 0 triggers GAP */
    sh_lane_bundle_init(&b);
    l0 = sh_lane_add(&b, 0, 100);
    l1 = sh_lane_add(&b, 1, 100);
    assert(sh_lane_rx(&b, l1, (const uint8_t *)"2|two", 5, 101, on_lane_deliver, &dlog) == SH_LANE_OK);
    assert(sh_lane_remove(&b, l0) == SH_LANE_ERR_GAP);
    sh_lane_bundle_destroy(&b);

    /* Backlog overflow (>1024 pending frames) */
    sh_lane_bundle_init(&b);
    l0 = sh_lane_add(&b, 0, 100);
    l1 = sh_lane_add(&b, 1, 100);
    char frame[32];
    for (uint64_t seq = 2; seq <= 1025; seq++) {
        int n = snprintf(frame, sizeof(frame), "%llu|x", (unsigned long long)seq);
        assert(sh_lane_rx(&b, l1, (const uint8_t *)frame, (size_t)n, 200, on_lane_deliver, &dlog) == SH_LANE_OK);
    }
    assert(b.pending_count == 1024);
    assert(sh_lane_rx(&b, l1, (const uint8_t *)"1026|x", 6, 201, on_lane_deliver, &dlog) == SH_LANE_ERR_BACKLOG);
    sh_lane_bundle_destroy(&b);
}

/* =========================================================================
 * C. stateTransport / stateDelta Zero-GC Engine Tests
 * ========================================================================= */

static void test_json_hash_ignore_server_now(void) {
    const char *j1 = "{\"t\":\"m.public\",\"serverNow\":1700000001,\"phase\":\"SHOP\",\"round\":3}";
    const char *j2 = "{\"serverNow\":1799999999,\"t\":\"m.public\",\"phase\":\"SHOP\",\"round\":3}";
    const char *j3 = "{\"t\":\"m.public\",\"phase\":\"SHOP\",\"round\":3,\"serverNow\":42}";
    const char *j4 = "{\"t\":\"m.public\",\"phase\":\"SHOP\",\"round\":3}";
    const char *j5 = "{\"t\":\"m.public\",\"phase\":\"SHOP\",\"round\":4,\"serverNow\":42}";
    const char *j6 = "{\"t\":\"m.public\",\"nested\":{\"serverNow\":1}}";
    const char *j7 = "{\"t\":\"m.public\",\"nested\":{\"serverNow\":2}}";

    uint64_t h1 = sh_json_hash_ignore_server_now((const uint8_t *)j1, strlen(j1));
    uint64_t h2 = sh_json_hash_ignore_server_now((const uint8_t *)j2, strlen(j2));
    uint64_t h3 = sh_json_hash_ignore_server_now((const uint8_t *)j3, strlen(j3));
    uint64_t h4 = sh_json_hash_ignore_server_now((const uint8_t *)j4, strlen(j4));
    uint64_t h5 = sh_json_hash_ignore_server_now((const uint8_t *)j5, strlen(j5));
    uint64_t h6 = sh_json_hash_ignore_server_now((const uint8_t *)j6, strlen(j6));
    uint64_t h7 = sh_json_hash_ignore_server_now((const uint8_t *)j7, strlen(j7));

    assert(h1 == h2 && h2 == h3 && h3 == h4);
    assert(h1 != h5);
    assert(h6 != h7); /* nested serverNow MUST affect hash */
}

static void test_state_delta_diff_edge_cases(void) {
    uint8_t patch[8192];
    size_t plen = 0;

    /* 1. Identical JSON -> empty patch [] */
    const char *s1 = "{\"t\":\"m.public\",\"hp\":100,\"arr\":[1,2,3],\"nested\":{\"a\":true}}";
    assert(sh_delta_diff_json((const uint8_t *)s1, strlen(s1), (const uint8_t *)s1, strlen(s1),
                              patch, sizeof(patch), &plen) == SH_DELTA_OK);
    assert(plen == 2 && memcmp(patch, "[]", 2) == 0);

    /* 2. Modify, add, delete, equal-length array element patch, unequal-length array replacement */
    const char *before = "{\"t\":\"m.public\",\"rm\":1,\"keep\":10,\"arr\":[1,2,3],\"grow\":[1,2],\"obj\":{\"a\":1,\"b\":2}}";
    const char *after  = "{\"t\":\"m.public\",\"keep\":10,\"arr\":[1,99,3],\"grow\":[1,2,3],\"obj\":{\"a\":1,\"c\":3},\"add\":\"hi\"}";
    assert(sh_delta_diff_json((const uint8_t *)before, strlen(before), (const uint8_t *)after, strlen(after),
                              patch, sizeof(patch), &plen) == SH_DELTA_OK);
    patch[plen] = '\0';
    const char *expected =
        "[[[\"rm\"]],[[\"arr\",1],99],[[\"grow\"],[1,2,3]],[[\"obj\",\"b\"]],[[\"obj\",\"c\"],3],[[\"add\"],\"hi\"]]";
    assert(strcmp((const char *)patch, expected) == 0);

    /* 3. Different top-level `t` -> SH_DELTA_FALLBACK_FULL */
    const char *t_a = "{\"t\":\"m.public\",\"x\":1}";
    const char *t_b = "{\"t\":\"m.private\",\"x\":1}";
    assert(sh_delta_diff_json((const uint8_t *)t_a, strlen(t_a), (const uint8_t *)t_b, strlen(t_b),
                              patch, sizeof(patch), &plen) == SH_DELTA_FALLBACK_FULL);

    /* 4. Unsafe keys (__proto__, prototype, constructor) -> SH_DELTA_FALLBACK_FULL */
    const char *u_ok     = "{\"t\":\"m.public\",\"x\":1}";
    const char *u_nested = "{\"t\":\"m.public\",\"nested\":{\"a\":1}}";
    const char *u_bad1   = "{\"t\":\"m.public\",\"__proto__\":{}}";
    const char *u_bad2   = "{\"t\":\"m.public\",\"nested\":{\"constructor\":1}}";
    const char *u_bad3   = "{\"t\":\"m.public\",\"prototype\":1}";
    assert(sh_delta_diff_json((const uint8_t *)u_ok, strlen(u_ok), (const uint8_t *)u_bad1, strlen(u_bad1),
                              patch, sizeof(patch), &plen) == SH_DELTA_FALLBACK_FULL);
    assert(sh_delta_diff_json((const uint8_t *)u_nested, strlen(u_nested), (const uint8_t *)u_bad2, strlen(u_bad2),
                              patch, sizeof(patch), &plen) == SH_DELTA_FALLBACK_FULL);
    assert(sh_delta_diff_json((const uint8_t *)u_bad3, strlen(u_bad3), (const uint8_t *)u_ok, strlen(u_ok),
                              patch, sizeof(patch), &plen) == SH_DELTA_FALLBACK_FULL);
    /* Even identical subtrees containing an unsafe key must reject (exact JS parity) */
    assert(sh_delta_diff_json((const uint8_t *)u_bad2, strlen(u_bad2), (const uint8_t *)u_bad2, strlen(u_bad2),
                              patch, sizeof(patch), &plen) == SH_DELTA_FALLBACK_FULL);

    /* 4b. MAX_OPS (4096) overflow -> SH_DELTA_FALLBACK_FULL */
    {
        size_t cap = 64 * 1024;
        char *m1 = (char *)malloc(cap);
        char *m2 = (char *)malloc(cap);
        assert(m1 && m2);
        size_t p1 = (size_t)snprintf(m1, cap, "{\"t\":\"m.public\",\"a\":[");
        size_t p2 = (size_t)snprintf(m2, cap, "{\"t\":\"m.public\",\"a\":[");
        for (int i = 0; i < 4097; i++) {
            if (i > 0) { m1[p1++] = ','; m2[p2++] = ','; }
            m1[p1++] = '0';
            m2[p2++] = '1';
        }
        m1[p1++] = ']'; m1[p1++] = '}';
        m2[p2++] = ']'; m2[p2++] = '}';
        uint8_t *big_patch = (uint8_t *)malloc(256 * 1024);
        assert(big_patch);
        assert(sh_delta_diff_json((const uint8_t *)m1, p1, (const uint8_t *)m2, p2,
                                  big_patch, 256 * 1024, &plen) == SH_DELTA_FALLBACK_FULL);
        free(big_patch);
        free(m1);
        free(m2);
    }

    /* 5. Numeric equality: 1 === 1.0, -0 === 0 */
    const char *n1 = "{\"t\":\"m.public\",\"a\":1,\"b\":-0}";
    const char *n2 = "{\"t\":\"m.public\",\"a\":1.0,\"b\":0}";
    assert(sh_delta_diff_json((const uint8_t *)n1, strlen(n1), (const uint8_t *)n2, strlen(n2),
                              patch, sizeof(patch), &plen) == SH_DELTA_OK);
    assert(plen == 2 && memcmp(patch, "[]", 2) == 0);

    /* 6. Depth > 64 -> SH_DELTA_FALLBACK_FULL */
    char deep_a[512], deep_b[512];
    size_t pa = 0, pb = 0;
    pa += (size_t)snprintf(deep_a + pa, sizeof(deep_a) - pa, "{\"t\":\"m.public\",\"d\":");
    pb += (size_t)snprintf(deep_b + pb, sizeof(deep_b) - pb, "{\"t\":\"m.public\",\"d\":");
    for (int d = 0; d < 66; d++) {
        deep_a[pa++] = '[';
        deep_b[pb++] = '[';
    }
    deep_a[pa++] = '1';
    deep_b[pb++] = '2';
    for (int d = 0; d < 66; d++) {
        deep_a[pa++] = ']';
        deep_b[pb++] = ']';
    }
    deep_a[pa++] = '}';
    deep_b[pb++] = '}';
    assert(sh_delta_diff_json((const uint8_t *)deep_a, pa, (const uint8_t *)deep_b, pb,
                              patch, sizeof(patch), &plen) == SH_DELTA_FALLBACK_FULL);
}

static void test_state_delta_engine_batch_fanout(void) {
    ShStateDelta *eng = sh_delta_create(64);
    assert(eng != NULL);

    /* Enable sockets 10, 11, 12, 13; leave socket 14 disabled (plain) */
    for (uint32_t s = 10; s <= 13; s++) {
        assert(sh_delta_socket_enable(eng, s, true) == SH_DELTA_OK);
    }
    assert(sh_delta_socket_enabled(eng, 10));
    assert(!sh_delta_socket_enabled(eng, 14));

    const char *pub1 =
        "{\"t\":\"m.public\",\"phase\":\"SHOP\",\"round\":1,\"gold\":10,"
        "\"players\":[{\"id\":\"p1\",\"hp\":100,\"lvl\":3},{\"id\":\"p2\",\"hp\":100,\"lvl\":3}]}";
    const char *pub2 =
        "{\"t\":\"m.public\",\"phase\":\"SHOP\",\"round\":1,\"gold\":12,"
        "\"players\":[{\"id\":\"p1\",\"hp\":100,\"lvl\":3},{\"id\":\"p2\",\"hp\":95,\"lvl\":3}]}";
    const char *pub3 =
        "{\"t\":\"m.public\",\"phase\":\"RESULT\",\"round\":10,\"winner\":\"p1\"}";

    uint64_t s1 = sh_delta_intern_snap(eng, SH_STATE_KIND_PUBLIC, (const uint8_t *)pub1, strlen(pub1));
    assert(s1 == 1 && !sh_delta_snap_is_terminal(eng, s1));

    uint32_t all_socks[5] = { 10, 11, 12, 13, 14 };
    ShDeltaGroup groups[8];
    uint32_t scratch[8];
    uint32_t gcount = 0;

    /* Tick 1: sockets 10..13 get full m.state; socket 14 gets plain pub1 */
    assert(sh_delta_prepare_batch(eng, SH_STATE_KIND_PUBLIC, s1, all_socks, 5,
                                  groups, 8, &gcount, scratch) == SH_DELTA_OK);
    assert(gcount == 2);
    for (uint32_t g = 0; g < gcount; g++) {
        if (groups[g].is_plain) {
            assert(groups[g].socket_count == 1 && groups[g].socket_ids[0] == 14);
            assert(groups[g].wire_len == strlen(pub1));
        } else {
            assert(!groups[g].is_delta && groups[g].socket_count == 4);
            const char *pfx = "{\"t\":\"m.state\",\"kind\":\"m.public\",\"seq\":1,\"full\":";
            assert(memcmp(groups[g].wire_ptr, pfx, strlen(pfx)) == 0);
        }
    }
    /* Commit only sockets 10, 11, 12 (leave 13 uncommitted to test multi-baseline grouping!) */
    assert(sh_delta_commit(eng, 10, SH_STATE_KIND_PUBLIC, s1) == SH_DELTA_OK);
    assert(sh_delta_commit(eng, 11, SH_STATE_KIND_PUBLIC, s1) == SH_DELTA_OK);
    assert(sh_delta_commit(eng, 12, SH_STATE_KIND_PUBLIC, s1) == SH_DELTA_OK);
    sh_delta_release_snap(eng, s1); /* refcount stays 3 (sockets 10,11,12) */

    /* Tick 2: sockets 10,11,12 share ONE delta group; socket 13 gets full; socket 14 gets plain */
    uint64_t s2 = sh_delta_intern_snap(eng, SH_STATE_KIND_PUBLIC, (const uint8_t *)pub2, strlen(pub2));
    assert(s2 == 2);
    assert(sh_delta_prepare_batch(eng, SH_STATE_KIND_PUBLIC, s2, all_socks, 5,
                                  groups, 8, &gcount, scratch) == SH_DELTA_OK);
    assert(gcount == 3);
    bool saw_delta = false, saw_full = false, saw_plain = false;
    for (uint32_t g = 0; g < gcount; g++) {
        if (groups[g].is_plain) {
            saw_plain = true;
            assert(groups[g].socket_count == 1 && groups[g].socket_ids[0] == 14);
        } else if (groups[g].is_delta) {
            saw_delta = true;
            assert(groups[g].socket_count == 3);
            assert(groups[g].prev_snap_id == s1);
            const char *want =
                "{\"t\":\"m.state\",\"kind\":\"m.public\",\"seq\":2,\"base\":1,"
                "\"patch\":[[[\"gold\"],12],[[\"players\",1,\"hp\"],95]]}";
            assert(groups[g].wire_len == strlen(want));
            assert(memcmp(groups[g].wire_ptr, want, groups[g].wire_len) == 0);
        } else {
            saw_full = true;
            assert(groups[g].socket_count == 1 && groups[g].socket_ids[0] == 13);
        }
        assert(sh_delta_commit_group(eng, SH_STATE_KIND_PUBLIC, s2, &groups[g]) == SH_DELTA_OK);
    }
    assert(saw_delta && saw_full && saw_plain);
    sh_delta_release_snap(eng, s2);

    /* s1 must have been deterministically reclaimed once all sockets moved to s2! */
    ShDeltaStats stats;
    sh_delta_get_stats(eng, &stats);
    assert(stats.active_snaps == 1); /* only s2 alive */
    assert(stats.delta_frames == 3 && stats.full_frames == 4);
    assert(stats.cache_misses == 1); /* diff computed ONCE for all 3 sockets! */

    /* Tick 3: terminal phase RESULT stays plain for ALL sockets */
    uint64_t s3 = sh_delta_intern_snap(eng, SH_STATE_KIND_PUBLIC, (const uint8_t *)pub3, strlen(pub3));
    assert(s3 == 3 && sh_delta_snap_is_terminal(eng, s3));
    assert(sh_delta_prepare_batch(eng, SH_STATE_KIND_PUBLIC, s3, all_socks, 5,
                                  groups, 8, &gcount, scratch) == SH_DELTA_OK);
    assert(gcount == 1 && groups[0].is_plain && groups[0].socket_count == 5);
    assert(groups[0].wire_len == strlen(pub3) && memcmp(groups[0].wire_ptr, pub3, strlen(pub3)) == 0);
    sh_delta_release_snap(eng, s3);

    /* Tick 4: FULL_OVERHEAD (64B) fallback when patch is larger than next_encoded + 64 */
    const char *priv_a = "{\"t\":\"m.private\",\"a\":1,\"b\":2,\"c\":3,\"d\":4,\"e\":5,\"f\":6,\"g\":7,\"h\":8}";
    const char *priv_b = "{\"t\":\"m.private\",\"a\":9,\"b\":8,\"c\":7,\"d\":6,\"e\":5,\"f\":4,\"g\":3,\"h\":2}";
    uint64_t pa = sh_delta_intern_snap(eng, SH_STATE_KIND_PRIVATE, (const uint8_t *)priv_a, strlen(priv_a));
    uint64_t pb = sh_delta_intern_snap(eng, SH_STATE_KIND_PRIVATE, (const uint8_t *)priv_b, strlen(priv_b));
    uint32_t one_sock[1] = { 10 };
    assert(sh_delta_prepare_batch(eng, SH_STATE_KIND_PRIVATE, pa, one_sock, 1,
                                  groups, 8, &gcount, scratch) == SH_DELTA_OK);
    assert(sh_delta_commit(eng, 10, SH_STATE_KIND_PRIVATE, pa) == SH_DELTA_OK);
    assert(sh_delta_prepare_batch(eng, SH_STATE_KIND_PRIVATE, pb, one_sock, 1,
                                  groups, 8, &gcount, scratch) == SH_DELTA_OK);
    /* Patch has 7 ops (~150B) >= strlen(priv_b) (68) + 64 = 132 -> must fall back to full! */
    assert(gcount == 1 && !groups[0].is_delta && !groups[0].is_plain);
    const char *pfx2 = "{\"t\":\"m.state\",\"kind\":\"m.private\",\"seq\":5,\"full\":";
    assert(memcmp(groups[0].wire_ptr, pfx2, strlen(pfx2)) == 0);
    sh_delta_release_snap(eng, pa);
    sh_delta_release_snap(eng, pb);

    /* Remove all sockets -> active_snaps drops to 0 (zero leaks!) */
    for (uint32_t s = 10; s <= 13; s++) sh_delta_socket_remove(eng, s);
    sh_delta_get_stats(eng, &stats);
    assert(stats.active_snaps == 0);

    sh_delta_destroy(eng);
}

/* =========================================================================
 * D. Cluster Link Binary Codec, Frame Inspector & Token Buckets Tests
 * ========================================================================= */

static void test_cluster_link_codec(void) {
    uint8_t buf[65536];
    ShLinkDecoded dec;
    ShLinkFanoutTarget out_t[16];

    /* 1. OPEN round-trip (with & without id) */
    size_t n = sh_link_encode_open(buf, sizeof(buf), 101, "peer-a", "https://example.test", "https", "abc_123.xyz");
    assert(n > 5);
    assert(sh_link_decode(buf, n, SH_LINK_FROM_COORDINATOR, &dec, NULL, 0) == SH_LINK_ERR_BAD_OPEN);
    assert(sh_link_decode(buf, n, SH_LINK_FROM_INGRESS, &dec, NULL, 0) == SH_LINK_OK);
    assert(dec.op == SH_LINK_OP_OPEN && dec.conn_id == 101 && dec.open_has_id);
    assert(dec.open_ip_len == 6 && memcmp(dec.open_ip_ptr, "peer-a", 6) == 0);
    assert(dec.open_proto_len == 5 && memcmp(dec.open_proto_ptr, "https", 5) == 0);
    assert(dec.open_id_len == 11 && memcmp(dec.open_id_ptr, "abc_123.xyz", 11) == 0);

    /* 2. DATA round-trip + client text size limit */
    const char *msg = "{\"t\":\"ping\",\"c\":123}";
    n = sh_link_encode_data(buf, sizeof(buf), 555, (const uint8_t *)msg, strlen(msg));
    assert(n == 5 + strlen(msg));
    assert(sh_link_decode(buf, n, SH_LINK_FROM_INGRESS, &dec, NULL, 0) == SH_LINK_OK);
    assert(dec.op == SH_LINK_OP_DATA && dec.conn_id == 555 && dec.data_len == strlen(msg));
    assert(memcmp(dec.data_ptr, msg, strlen(msg)) == 0);

    /* 3. CLOSE round-trip + invalid code clamp to 1006 */
    n = sh_link_encode_close(buf, sizeof(buf), 77, 1008, (const uint8_t *)"rate limit", 10);
    assert(n == 5 + 2 + 10);
    assert(sh_link_decode(buf, n, SH_LINK_FROM_COORDINATOR, &dec, NULL, 0) == SH_LINK_OK);
    assert(dec.op == SH_LINK_OP_CLOSE && dec.close_code == 1008 && dec.data_len == 10);

    n = sh_link_encode_close(buf, sizeof(buf), 77, 999, (const uint8_t *)"bad", 3);
    assert(sh_link_decode(buf, n, SH_LINK_FROM_COORDINATOR, &dec, NULL, 0) == SH_LINK_OK);
    assert(dec.close_code == SH_LINK_ABNORMAL_CODE);

    /* 4. OP.FANOUT round-trip (prefix + shared + suffix) + duplicate connId rejection */
    const char *p0 = "1|", *s0 = "";
    const char *p1 = "42|", *s1 = "\n";
    const char *shared = "{\"t\":\"m.state\",\"kind\":\"m.public\",\"seq\":5,\"patch\":[]}";
    ShLinkFanoutTarget in_t[2] = {
        { .conn_id = 10, .prefix_ptr = (const uint8_t *)p0, .prefix_len = 2, .suffix_ptr = (const uint8_t *)s0, .suffix_len = 0 },
        { .conn_id = 20, .prefix_ptr = (const uint8_t *)p1, .prefix_len = 3, .suffix_ptr = (const uint8_t *)s1, .suffix_len = 1 },
    };
    n = sh_link_encode_fanout(buf, sizeof(buf), in_t, 2, (const uint8_t *)shared, strlen(shared));
    assert(n == 5 + 24 + 2 + 0 + 3 + 1 + strlen(shared));
    assert(sh_link_decode(buf, n, SH_LINK_FROM_INGRESS, &dec, out_t, 16) == SH_LINK_ERR_BAD_FANOUT);
    assert(sh_link_decode(buf, n, SH_LINK_FROM_COORDINATOR, &dec, out_t, 16) == SH_LINK_OK);
    assert(dec.op == SH_LINK_OP_FANOUT && dec.target_count == 2);
    assert(dec.data_len == strlen(shared) && memcmp(dec.data_ptr, shared, dec.data_len) == 0);
    assert(out_t[0].conn_id == 10 && out_t[0].prefix_len == 2 && memcmp(out_t[0].prefix_ptr, "1|", 2) == 0);
    assert(out_t[1].conn_id == 20 && out_t[1].prefix_len == 3 && out_t[1].suffix_len == 1);

    /* Duplicate connId in FANOUT must be rejected */
    in_t[1].conn_id = 10;
    n = sh_link_encode_fanout(buf, sizeof(buf), in_t, 2, (const uint8_t *)shared, strlen(shared));
    assert(sh_link_decode(buf, n, SH_LINK_FROM_COORDINATOR, &dec, out_t, 16) == SH_LINK_ERR_BAD_FANOUT);
}

static void test_frame_inspector(void) {
    ShFrameInspect ins;

    /* All 11 COMPRESSIBLE types */
    const char *comp_types[] = {
        "m.public", "m.private", "m.state", "m.unitStats", "m.field",
        "m.damage", "b.damage", "b.start", "b.snap", "b.ev", "b.ext"
    };
    for (size_t i = 0; i < sizeof(comp_types) / sizeof(comp_types[0]); i++) {
        char j[128];
        int n = snprintf(j, sizeof(j), "{\"t\":\"%s\",\"rid\":77}", comp_types[i]);
        sh_net_inspect_frame((const uint8_t *)j, (size_t)n, &ins);
        assert(ins.valid_utf8 && ins.valid_object && ins.has_type);
        assert(ins.is_compressible && !ins.is_heavy);
        assert(ins.has_rid && ins.rid_is_int && ins.rid_int == 77);
    }

    /* All 17 HEAVY_TYPES */
    const char *heavy_types[] = {
        "g.watch", "room.loadout", "room.ownership", "room.diy", "room.elo",
        "room.trophies", "rc.verify", "room.skins", "room.card", "queue.join",
        "room.list", "room.spectate", "room.setPlugins", "plugins.preview",
        "room.rerollSetup", "room.proposeVersion", "state.resync"
    };
    for (size_t i = 0; i < sizeof(heavy_types) / sizeof(heavy_types[0]); i++) {
        char j[128];
        int n = snprintf(j, sizeof(j), "{\"rid\":1234,\"t\":\"%s\"}", heavy_types[i]);
        sh_net_inspect_frame((const uint8_t *)j, (size_t)n, &ins);
        assert(ins.valid_utf8 && ins.valid_object && ins.has_type);
        assert(ins.is_heavy && !ins.is_compressible);
        assert(ins.has_rid && ins.rid_int == 1234);
    }

    /* Non-compressible / non-heavy control frame (`welcome`, `ping`) */
    const char *wel = "{\"t\":\"welcome\",\"token\":\"secret\"}";
    sh_net_inspect_frame((const uint8_t *)wel, strlen(wel), &ins);
    assert(ins.valid_object && !ins.is_compressible && !ins.is_heavy && !ins.is_state_kind);

    /* Terminal phase check (including nested decoy phase & reversed key order) */
    const char *pub_play = "{\"nested\":{\"phase\":\"RESULT\",\"t\":\"welcome\"},\"t\":\"m.public\",\"phase\":\"PLAY\"}";
    sh_net_inspect_frame((const uint8_t *)pub_play, strlen(pub_play), &ins);
    assert(ins.valid_object && ins.is_state_kind && ins.is_compressible && !ins.is_terminal_public);

    const char *pub_end = "{\"phase\":\"ENDED\",\"t\":\"m.public\"}";
    sh_net_inspect_frame((const uint8_t *)pub_end, strlen(pub_end), &ins);
    assert(ins.valid_object && ins.is_state_kind && ins.is_terminal_public);

    /* Invalid UTF-8 rejected immediately */
    const uint8_t bad_u8[] = { '{', '"', 't', '"', ':', '"', 0xFF, '"', '}' };
    sh_net_inspect_frame(bad_u8, sizeof(bad_u8), &ins);
    assert(!ins.valid_utf8 && !ins.valid_object);
}

static void test_rate_limiter_32b(void) {
    assert(sizeof(ShConnRateLimit) == 32);
    ShConnRateLimit rl;
    sh_ratelimit_init(&rl, 10000, NULL);

    /* Burst of 40 general messages allowed at t=10000 */
    for (int i = 0; i < 40; i++) {
        assert(sh_ratelimit_take(&rl, 10000, false, NULL) == SH_RL_ALLOW);
    }
    /* 41st..440th (400 drops) denied; 401st drop triggers SH_RL_CLOSE_ABUSE! */
    for (int i = 0; i < 400; i++) {
        assert(sh_ratelimit_take(&rl, 10000, false, NULL) == SH_RL_DENY_GENERAL);
    }
    assert(sh_ratelimit_take(&rl, 10000, false, NULL) == SH_RL_CLOSE_ABUSE);
    assert((rl.flags & SH_RL_FLAG_ABUSE_CLOSED) != 0);

    /* Heavy bucket: SH_NET_HEAVY_PER_SEC/s burst SH_NET_HEAVY_BURST */
    sh_ratelimit_init(&rl, 20000, NULL);
    for (uint32_t i = 0; i < SH_NET_HEAVY_BURST; i++) {
        assert(sh_ratelimit_take(&rl, 20000, true, NULL) == SH_RL_ALLOW);
    }
    assert(sh_ratelimit_take(&rl, 20000, true, NULL) == SH_RL_DENY_HEAVY);
    /* Normal traffic still allowed since general bucket has tokens left */
    assert(sh_ratelimit_take(&rl, 20000, false, NULL) == SH_RL_ALLOW);
    /* After 1000 ms -> SH_NET_HEAVY_PER_SEC heavy tokens refilled */
    for (uint32_t i = 0; i < SH_NET_HEAVY_PER_SEC; i++) {
        assert(sh_ratelimit_take(&rl, 21000, true, NULL) == SH_RL_ALLOW);
    }
    assert(sh_ratelimit_take(&rl, 21000, true, NULL) == SH_RL_DENY_HEAVY);

    /* Drop window resets after 1000 ms */
    sh_ratelimit_init(&rl, 30000, NULL);
    for (int i = 0; i < 40; i++) assert(sh_ratelimit_take(&rl, 30000, false, NULL) == SH_RL_ALLOW);
    for (int i = 0; i < 300; i++) assert(sh_ratelimit_take(&rl, 30000, false, NULL) == SH_RL_DENY_GENERAL);
    /* 1000 ms later: tokens refill to 40, drain again, 300 more drops don't trigger abuse */
    for (int i = 0; i < 40; i++) assert(sh_ratelimit_take(&rl, 31000, false, NULL) == SH_RL_ALLOW);
    for (int i = 0; i < 300; i++) assert(sh_ratelimit_take(&rl, 31000, false, NULL) == SH_RL_DENY_GENERAL);
    assert((rl.flags & SH_RL_FLAG_ABUSE_CLOSED) == 0);
}

int main(void) {
    printf("=== Stronghold-Engine-C sh_net Unit Test Suite ===\n");
    RUN_TEST(test_ws_mask_avx2_vs_scalar);
    RUN_TEST(test_ws_framing_rfc6455);
    RUN_TEST(test_utf8_validation);
    RUN_TEST(test_lane_split_and_ack);
    RUN_TEST(test_lane_tx_replay_ring);
    RUN_TEST(test_lane_rx_merge_dedup_gap_backlog);
    RUN_TEST(test_json_hash_ignore_server_now);
    RUN_TEST(test_state_delta_diff_edge_cases);
    RUN_TEST(test_state_delta_engine_batch_fanout);
    RUN_TEST(test_cluster_link_codec);
    RUN_TEST(test_frame_inspector);
    RUN_TEST(test_rate_limiter_32b);
    printf("\nAll %d test suites PASSED!\n", g_tests_passed);
    return 0;
}
