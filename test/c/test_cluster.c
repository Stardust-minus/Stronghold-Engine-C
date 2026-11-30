#define _GNU_SOURCE

#include "stronghold/sh_cluster.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* =========================================================================
 * Test Harness
 * ========================================================================= */

static int g_pass = 0;
static int g_fail = 0;

#define ASSERT_TRUE(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
    } \
} while (0)

#define ASSERT_EQ_INT(a, b, msg) do { \
    long long _a = (long long)(a), _b = (long long)(b); \
    if (_a == _b) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s (got %lld, expected %lld)\n", \
                __FILE__, __LINE__, (msg), _a, _b); \
    } \
} while (0)

#define ASSERT_STR_EQ(a, b, msg) do { \
    const char *_a = (a), *_b = (b); \
    if (_a && _b && strcmp(_a, _b) == 0) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s (got '%s', expected '%s')\n", \
                __FILE__, __LINE__, (msg), _a ? _a : "(null)", _b ? _b : "(null)"); \
    } \
} while (0)

/* =========================================================================
 * 1. NIST FIPS 180-4 SHA-256 & RFC 4231 HMAC-SHA256
 * ========================================================================= */

static void test_sha256_fips_vectors(void) {
    uint8_t digest[32];
    char hex[65];

    /* Vector 1: empty string */
    sh_sha256((const uint8_t *)"", 0, digest);
    sh_hex_encode(digest, 32, hex, sizeof(hex));
    ASSERT_STR_EQ(
        hex,
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
        "SHA-256 empty string");

    /* Vector 2: "abc" */
    sh_sha256((const uint8_t *)"abc", 3, digest);
    sh_hex_encode(digest, 32, hex, sizeof(hex));
    ASSERT_STR_EQ(
        hex,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        "SHA-256 'abc'");

    /* Vector 3: 448-bit (56-byte) message crossing single-block padding boundary */
    const char *v3 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sh_sha256((const uint8_t *)v3, strlen(v3), digest);
    sh_hex_encode(digest, 32, hex, sizeof(hex));
    ASSERT_STR_EQ(
        hex,
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
        "SHA-256 448-bit NIST vector");

    /* Vector 4: 896-bit (112-byte) multi-block message */
    const char *v4 =
        "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
        "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    sh_sha256((const uint8_t *)v4, strlen(v4), digest);
    sh_hex_encode(digest, 32, hex, sizeof(hex));
    ASSERT_STR_EQ(
        hex,
        "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1",
        "SHA-256 896-bit NIST vector");

    /* Streaming equivalence across odd chunk sizes */
    ShSha256Ctx ctx;
    sh_sha256_init(&ctx);
    const uint8_t *p = (const uint8_t *)v4;
    size_t rem = strlen(v4);
    size_t chunks[] = { 1, 7, 19, 63, 2, 20 };
    for (size_t i = 0; i < sizeof(chunks) / sizeof(chunks[0]) && rem > 0; i++) {
        size_t take = chunks[i] < rem ? chunks[i] : rem;
        sh_sha256_update(&ctx, p, take);
        p += take;
        rem -= take;
    }
    if (rem > 0) sh_sha256_update(&ctx, p, rem);
    uint8_t digest_stream[32];
    sh_sha256_final(&ctx, digest_stream);
    ASSERT_TRUE(sh_ct_equal(digest, digest_stream, 32), "SHA-256 streaming matches one-shot");

    /* Vector 5: 1,000,000 repetitions of 'a' */
    uint8_t a_block[1000];
    memset(a_block, 'a', sizeof(a_block));
    sh_sha256_init(&ctx);
    for (int i = 0; i < 1000; i++) {
        sh_sha256_update(&ctx, a_block, sizeof(a_block));
    }
    sh_sha256_final(&ctx, digest);
    sh_hex_encode(digest, 32, hex, sizeof(hex));
    ASSERT_STR_EQ(
        hex,
        "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
        "SHA-256 1,000,000 'a' NIST vector");
}

static void test_hmac_sha256_rfc4231(void) {
    uint8_t mac[32];
    char hex[65];

    /* RFC 4231 Test Case 1 */
    uint8_t key1[20];
    memset(key1, 0x0b, sizeof(key1));
    const char *data1 = "Hi There";
    sh_hmac_sha256(key1, sizeof(key1), (const uint8_t *)data1, strlen(data1), mac);
    sh_hex_encode(mac, 32, hex, sizeof(hex));
    ASSERT_STR_EQ(
        hex,
        "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7",
        "RFC 4231 HMAC-SHA256 Test Case 1");

    /* RFC 4231 Test Case 2 */
    const char *key2 = "Jefe";
    const char *data2 = "what do ya want for nothing?";
    sh_hmac_sha256((const uint8_t *)key2, strlen(key2), (const uint8_t *)data2, strlen(data2), mac);
    sh_hex_encode(mac, 32, hex, sizeof(hex));
    ASSERT_STR_EQ(
        hex,
        "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843",
        "RFC 4231 HMAC-SHA256 Test Case 2");

    /* RFC 4231 Test Case 3 */
    uint8_t key3[20];
    uint8_t data3[50];
    memset(key3, 0xaa, sizeof(key3));
    memset(data3, 0xdd, sizeof(data3));
    sh_hmac_sha256(key3, sizeof(key3), data3, sizeof(data3), mac);
    sh_hex_encode(mac, 32, hex, sizeof(hex));
    ASSERT_STR_EQ(
        hex,
        "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe",
        "RFC 4231 HMAC-SHA256 Test Case 3");

    /* RFC 4231 Test Case 4 */
    uint8_t key4[25];
    for (size_t i = 0; i < sizeof(key4); i++) key4[i] = (uint8_t)(i + 1u);
    uint8_t data4[50];
    memset(data4, 0xcd, sizeof(data4));
    sh_hmac_sha256(key4, sizeof(key4), data4, sizeof(data4), mac);
    sh_hex_encode(mac, 32, hex, sizeof(hex));
    ASSERT_STR_EQ(
        hex,
        "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b",
        "RFC 4231 HMAC-SHA256 Test Case 4");

    /* RFC 4231 Test Case 6 (key > block size 64 bytes -> 131 bytes) */
    uint8_t key6[131];
    memset(key6, 0xaa, sizeof(key6));
    const char *data6 = "Test Using Larger Than Block-Size Key - Hash Key First";
    sh_hmac_sha256(key6, sizeof(key6), (const uint8_t *)data6, strlen(data6), mac);
    sh_hex_encode(mac, 32, hex, sizeof(hex));
    ASSERT_STR_EQ(
        hex,
        "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54",
        "RFC 4231 HMAC-SHA256 Test Case 6 (131-byte key)");
}

static void test_b64url_ct_and_rng(void) {
    /* Constant-time compare */
    const uint8_t a[4] = { 1, 2, 3, 4 };
    const uint8_t b[4] = { 1, 2, 3, 4 };
    const uint8_t c[4] = { 1, 2, 3, 5 };
    ASSERT_TRUE(sh_ct_equal(a, b, 4), "ct_equal matching bytes");
    ASSERT_TRUE(!sh_ct_equal(a, c, 4), "ct_equal differing bytes");
    ASSERT_TRUE(sh_ct_equal(NULL, NULL, 0), "ct_equal zero length");

    /* Base64url round-trip for lengths 0..64 */
    for (size_t len = 0; len <= 64; len++) {
        uint8_t raw[64] = {0};
        for (size_t i = 0; i < len; i++) raw[i] = (uint8_t)(i * 37u + 13u);
        char enc[128];
        size_t enc_len = sh_b64url_encode(raw, len, enc, sizeof(enc));
        ASSERT_EQ_INT(enc_len, sh_b64url_encoded_len(len), "b64url encoded length exact");
        uint8_t dec[64];
        size_t dec_len = 999;
        ASSERT_TRUE(sh_b64url_decode(enc, enc_len, dec, sizeof(dec), &dec_len),
                    "b64url decode round-trip succeeds");
        ASSERT_EQ_INT(dec_len, len, "b64url decoded length matches");
        if (len > 0) {
            ASSERT_TRUE(memcmp(raw, dec, len) == 0, "b64url decoded bytes exact match");
        }
    }

    /* Non-canonical / malformed base64url rejections */
    uint8_t dec[32];
    size_t dec_len = 0;
    ASSERT_TRUE(!sh_b64url_decode("A", 1, dec, sizeof(dec), &dec_len), "rejects len % 4 == 1");
    ASSERT_TRUE(!sh_b64url_decode("AA==", 4, dec, sizeof(dec), &dec_len), "rejects '=' padding");
    ASSERT_TRUE(!sh_b64url_decode("ab+c", 4, dec, sizeof(dec), &dec_len), "rejects '+'");
    ASSERT_TRUE(!sh_b64url_decode("ab/c", 4, dec, sizeof(dec), &dec_len), "rejects '/'");
    ASSERT_TRUE(!sh_b64url_decode("AB", 2, dec, sizeof(dec), &dec_len),
                "rejects non-canonical 4 trailing bits (rem=2)");
    ASSERT_TRUE(sh_b64url_decode("AA", 2, dec, sizeof(dec), &dec_len) && dec_len == 1 && dec[0] == 0,
                "accepts canonical rem=2");
    ASSERT_TRUE(!sh_b64url_decode("AAB", 3, dec, sizeof(dec), &dec_len),
                "rejects non-canonical 2 trailing bits (rem=3)");
    ASSERT_TRUE(sh_b64url_decode("AAA", 3, dec, sizeof(dec), &dec_len) && dec_len == 2,
                "accepts canonical rem=3");

    /* CSPRNG */
    uint8_t r1[32], r2[32];
    ASSERT_TRUE(sh_random_bytes(r1, sizeof(r1)), "sh_random_bytes 1 succeeds");
    ASSERT_TRUE(sh_random_bytes(r2, sizeof(r2)), "sh_random_bytes 2 succeeds");
    ASSERT_TRUE(!sh_ct_equal(r1, r2, sizeof(r1)), "two 32-byte CSPRNG outputs differ");
}

/* =========================================================================
 * 2. Admission Tickets (tickets.js exact match)
 * ========================================================================= */

static void test_admission_tickets(void) {
    uint8_t key[32];
    for (size_t i = 0; i < sizeof(key); i++) key[i] = (uint8_t)(0x10u + i);

    ShTicketAuthority auth;
    ASSERT_TRUE(sh_ticket_authority_init(&auth, key, sizeof(key), NULL, 30000, 500),
                "ticket authority init valid");
    ASSERT_TRUE(!sh_ticket_authority_init(&auth, key, 16, NULL, 30000, 500),
                "ticket authority rejects short key");
    ASSERT_TRUE(!sh_ticket_authority_init(&auth, key, 32, NULL, 0, 500),
                "ticket authority rejects ttl=0");
    ASSERT_TRUE(!sh_ticket_authority_init(&auth, key, 32, NULL, 30000, 2001),
                "ticket authority rejects future_skew > 2000");

    /* Re-init clean */
    ASSERT_TRUE(sh_ticket_authority_init(&auth, key, sizeof(key), NULL, 30000, 500),
                "ticket authority re-init");

    ShTicketClaims claims;
    memset(&claims, 0, sizeof(claims));
    strcpy(claims.session_id, "sess-001");
    strcpy(claims.room_code, "ABCD");
    strcpy(claims.assignment_id, "asgn-99");
    strcpy(claims.node_id, "node-1");
    strcpy(claims.role, "player");
    strcpy(claims.build, "0123456789abcdef0123456789abcdef01234567");
    claims.protocol = 1;

    int64_t t0 = INT64_C(1700000000000);
    char token[SH_TICKET_MAX_BYTES + 1];
    size_t tlen = sh_ticket_sign(&auth, &claims, t0, NULL, token, sizeof(token));
    ASSERT_TRUE(tlen > 60 && tlen <= SH_TICKET_MAX_BYTES, "ticket sign produces bounded token");

    ShTicketPayload out;
    ASSERT_TRUE(sh_ticket_verify(&auth, token, tlen, &claims, t0 + 1000, &out),
                "ticket verify succeeds for live claims");
    ASSERT_EQ_INT(out.v, 1, "ticket payload v==1");
    ASSERT_STR_EQ(out.iss, "stronghold-cluster", "ticket payload iss matches default");
    ASSERT_EQ_INT(out.iat, t0, "ticket payload iat exact");
    ASSERT_EQ_INT(out.exp, t0 + 30000, "ticket payload exp exact");
    ASSERT_EQ_INT(strlen(out.jti), 22, "ticket jti is 22 chars");
    ASSERT_STR_EQ(out.claims.room_code, "ABCD", "ticket roomCode exact");

    /* Future skew boundary: iat - now <= 500 allowed, 501 rejected */
    ASSERT_TRUE(sh_ticket_verify(&auth, token, tlen, &claims, t0 - 500, NULL),
                "ticket verify accepts within future_skew_ms");
    ASSERT_TRUE(!sh_ticket_verify(&auth, token, tlen, &claims, t0 - 501, NULL),
                "ticket verify rejects beyond future_skew_ms");

    /* Strict expiry: now == exp rejected, now == exp - 1 accepted */
    ASSERT_TRUE(sh_ticket_verify(&auth, token, tlen, &claims, t0 + 29999, NULL),
                "ticket verify accepts at exp - 1");
    ASSERT_TRUE(!sh_ticket_verify(&auth, token, tlen, &claims, t0 + 30000, NULL),
                "ticket verify rejects at now == exp");

    /* Live claim mismatch rejected */
    ShTicketClaims wrong = claims;
    strcpy(wrong.role, "spectator");
    ASSERT_TRUE(!sh_ticket_verify(&auth, token, tlen, &wrong, t0 + 1000, NULL),
                "ticket verify rejects role mismatch");

    /* Tampered signature rejected */
    char tampered[SH_TICKET_MAX_BYTES + 1];
    memcpy(tampered, token, tlen + 1);
    tampered[tlen - 2] = (tampered[tlen - 2] == 'A') ? 'B' : 'A';
    ASSERT_TRUE(!sh_ticket_verify(&auth, tampered, tlen, &claims, t0 + 1000, NULL),
                "ticket verify rejects tampered signature");

    /* Non-canonical base64url signature (flip lowest unused bit of 43rd char) rejected */
    memcpy(tampered, token, tlen + 1);
    /* 43rd char is always in [AEIMQUYcgkosw048]; changing A->B or incrementing index by 1 sets bit 0 */
    char last = tampered[tlen - 1];
    tampered[tlen - 1] = (last == 'A') ? 'B' : (last == '8' ? '9' : (char)(last + 1));
    ASSERT_TRUE(!sh_ticket_verify(&auth, tampered, tlen, &claims, t0 + 1000, NULL),
                "ticket verify rejects non-canonical trailing bits in signature");

    /* Extra whitespace in JSON payload — EVEN WITH VALID HMAC — must be rejected! */
    char ws_json[1024];
    int wn = snprintf(
        ws_json, sizeof(ws_json),
        "{ \"v\":1,\"iss\":\"stronghold-cluster\",\"iat\":%lld,\"exp\":%lld"
        ",\"jti\":\"%s\",\"sessionId\":\"%s\",\"roomCode\":\"%s\""
        ",\"assignmentId\":\"%s\",\"nodeId\":\"%s\",\"role\":\"%s\""
        ",\"build\":\"%s\",\"protocol\":1}",
        (long long)t0, (long long)(t0 + 30000), out.jti,
        claims.session_id, claims.room_code, claims.assignment_id,
        claims.node_id, claims.role, claims.build);
    ASSERT_TRUE(wn > 0, "formatted whitespace json");
    char ws_body[2048];
    size_t ws_blen = sh_b64url_encode((const uint8_t *)ws_json, (size_t)wn, ws_body, sizeof(ws_body));
    uint8_t ws_mac[32];
    sh_hmac_sha256(key, sizeof(key), (const uint8_t *)ws_body, ws_blen, ws_mac);
    char ws_sig[44];
    sh_b64url_encode(ws_mac, 32, ws_sig, sizeof(ws_sig));
    char ws_tok[2200];
    int wtlen = snprintf(ws_tok, sizeof(ws_tok), "%s.%s", ws_body, ws_sig);
    ASSERT_TRUE(!sh_ticket_verify(&auth, ws_tok, (size_t)wtlen, &claims, t0 + 1000, NULL),
                "ticket verify rejects extra whitespace even with valid HMAC");
}

/* =========================================================================
 * 3. Private HTTP RPC Auth (stronghold-rpc-v1) & Link Mutual Auth
 * ========================================================================= */

static void test_rpc_and_link_auth(void) {
    uint8_t key[32];
    for (size_t i = 0; i < sizeof(key); i++) key[i] = (uint8_t)(0x40u + i);

    ShRpcAuth rpc;
    ASSERT_TRUE(sh_rpc_auth_init(&rpc, key, sizeof(key), "node-alpha", 10000, 1000, 128),
                "rpc auth init");

    const char *body = "{\"id\":\"req1\",\"op\":\"status\",\"payload\":{}}";
    int64_t t0 = INT64_C(1700000000000);
    ShRpcHeaders hdr;
    ASSERT_TRUE(sh_rpc_sign(&rpc, SH_RPC_PATH, (const uint8_t *)body, strlen(body), t0, NULL, &hdr),
                "rpc sign default path");
    ASSERT_EQ_INT(strlen(hdr.nonce), 32, "rpc nonce 32 hex chars");
    ASSERT_EQ_INT(strlen(hdr.signature), 64, "rpc signature 64 hex chars");

    /* Tampered body rejected WITHOUT consuming nonce */
    const char *bad_body = "{\"id\":\"req1\",\"op\":\"status\",\"payload\":{\"x\":1}}";
    ASSERT_TRUE(!sh_rpc_verify(&rpc, SH_RPC_PATH, &hdr, (const uint8_t *)bad_body, strlen(bad_body), t0 + 100),
                "rpc verify rejects tampered body");

    /* Wrong path rejected */
    ASSERT_TRUE(!sh_rpc_verify(&rpc, SH_RPC_PREPARE_PATH, &hdr, (const uint8_t *)body, strlen(body), t0 + 100),
                "rpc verify rejects mismatched path");

    /* Valid request accepted (proves earlier bad-body did not consume nonce) */
    ASSERT_TRUE(sh_rpc_verify(&rpc, SH_RPC_PATH, &hdr, (const uint8_t *)body, strlen(body), t0 + 100),
                "rpc verify accepts authentic request");

    /* Single-use nonce replay rejected */
    ASSERT_TRUE(!sh_rpc_verify(&rpc, SH_RPC_PATH, &hdr, (const uint8_t *)body, strlen(body), t0 + 200),
                "rpc verify rejects replayed nonce");

    /* Expiry & future bounds */
    ShRpcHeaders hdr2;
    ASSERT_TRUE(sh_rpc_sign(&rpc, SH_RPC_PREPARE_PATH, (const uint8_t *)body, strlen(body), t0, NULL, &hdr2),
                "rpc sign prepare path");
    ASSERT_TRUE(!sh_rpc_verify(&rpc, SH_RPC_PREPARE_PATH, &hdr2, (const uint8_t *)body, strlen(body), t0 - 1001),
                "rpc verify rejects future > max_future_ms");
    ASSERT_TRUE(!sh_rpc_verify(&rpc, SH_RPC_PREPARE_PATH, &hdr2, (const uint8_t *)body, strlen(body), t0 + 10000),
                "rpc verify rejects expired (at + maxAgeMs <= now)");
    ASSERT_TRUE(sh_rpc_verify(&rpc, SH_RPC_PREPARE_PATH, &hdr2, (const uint8_t *)body, strlen(body), t0 + 9999),
                "rpc verify accepts at edge (at + maxAgeMs - 1)");

    /* Sweep clears expired nonces */
    ASSERT_EQ_INT(sh_nonce_cache_sweep(&rpc.nonces, t0 + 10000), 0,
                  "nonce cache sweep expires old entries");

    sh_rpc_auth_destroy(&rpc);

    /* Link mutual auth */
    ShLinkAuth link;
    ASSERT_TRUE(sh_link_auth_init(&link, key, sizeof(key), "ingress-01", 10000, 1000, 128),
                "link auth init");

    ShRpcHeaders lhdr;
    ASSERT_TRUE(sh_link_sign(&link, t0, NULL, &lhdr), "link sign succeeds");

    char accepted_nonce[33];
    ASSERT_TRUE(sh_link_verify(&link, &lhdr, t0 + 50, accepted_nonce),
                "link verify accepts authentic upgrade");
    ASSERT_STR_EQ(accepted_nonce, lhdr.nonce, "link verify returns exact accepted nonce");

    /* Single-use nonce replay on link upgrade rejected */
    ASSERT_TRUE(!sh_link_verify(&link, &lhdr, t0 + 60, NULL),
                "link verify rejects replayed upgrade nonce");

    /* Coordinator 101 X-Ark-Cluster-Link-Proof */
    char proof[65];
    ASSERT_TRUE(sh_link_proof(&link, accepted_nonce, proof), "link proof generated");
    ASSERT_EQ_INT(strlen(proof), 64, "link proof is 64 hex chars");
    ASSERT_TRUE(sh_link_verify_proof(&link, accepted_nonce, proof),
                "link proof verifies");

    /* Tampered proof rejected */
    proof[0] = (proof[0] == '0') ? '1' : '0';
    ASSERT_TRUE(!sh_link_verify_proof(&link, accepted_nonce, proof),
                "tampered link proof rejected");

    /* Wrong key proof rejected */
    uint8_t other_key[32];
    memset(other_key, 0x99, sizeof(other_key));
    ShLinkAuth link_other;
    ASSERT_TRUE(sh_link_auth_init(&link_other, other_key, sizeof(other_key), "ingress-01", 10000, 1000, 64),
                "other link auth init");
    ASSERT_TRUE(sh_link_proof(&link_other, accepted_nonce, proof), "other key proof generated");
    ASSERT_TRUE(!sh_link_verify_proof(&link, accepted_nonce, proof),
                "wrong-key link proof rejected");

    sh_link_auth_destroy(&link_other);
    sh_link_auth_destroy(&link);
}

/* =========================================================================
 * 4. OnlineLimit Hot-Reload File Watcher (onlineLimit.js)
 * ========================================================================= */

typedef struct MaintSpy {
    int  calls;
    bool last;
} MaintSpy;

static void on_maint_spy(bool on, void *ud) {
    MaintSpy *s = (MaintSpy *)ud;
    s->calls++;
    s->last = on;
}

static bool write_text_file_atomic(const char *path, const char *content) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    size_t len = strlen(content);
    ssize_t n = write(fd, content, len);
    close(fd);
    if (n != (ssize_t)len) {
        unlink(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

static void test_online_limit(void) {
    /* Pure parser checks */
    ShOnlineLimitValues v;
    ASSERT_TRUE(sh_online_limit_parse("{}", 2, &v) && v.limit == 0 && !v.maintenance,
                "onlineLimit parse empty object");
    const char *full_js =
        "{ \"limit\": 3000, \"maxRooms\": 500, \"maxRoomsPerAddr\": 24, "
        "\"maxMatchesPerAddr\": 12, \"maxBots\": 200, \"maxBotsPerAddr\": 60, \"maintenance\": 1 }";
    ASSERT_TRUE(sh_online_limit_parse(full_js, strlen(full_js), &v), "onlineLimit parse all 7 keys");
    ASSERT_EQ_INT(v.limit, 3000, "onlineLimit limit==3000");
    ASSERT_EQ_INT(v.max_rooms, 500, "onlineLimit maxRooms==500");
    ASSERT_EQ_INT(v.max_rooms_per_addr, 24, "onlineLimit maxRoomsPerAddr==24");
    ASSERT_EQ_INT(v.max_matches_per_addr, 12, "onlineLimit maxMatchesPerAddr==12");
    ASSERT_EQ_INT(v.max_bots, 200, "onlineLimit maxBots==200");
    ASSERT_EQ_INT(v.max_bots_per_addr, 60, "onlineLimit maxBotsPerAddr==60");
    ASSERT_TRUE(v.maintenance, "onlineLimit maintenance==true");

    ASSERT_TRUE(!sh_online_limit_parse("{\"maintenance\":true}", 20, &v),
                "onlineLimit rejects boolean true for maintenance");
    ASSERT_TRUE(!sh_online_limit_parse("{\"maintenance\":false}", 21, &v),
                "onlineLimit rejects boolean false for maintenance");
    ASSERT_TRUE(!sh_online_limit_parse("{\"maintenance\":2}", 17, &v),
                "onlineLimit rejects maintenance==2");
    ASSERT_TRUE(!sh_online_limit_parse("{\"limit\":1000001}", 17, &v),
                "onlineLimit rejects > 1000000");
    ASSERT_TRUE(!sh_online_limit_parse("{\"limit\":-1}", 12, &v),
                "onlineLimit rejects negative limit");
    ASSERT_TRUE(!sh_online_limit_parse("{\"limit\":10,\"extra\":1}", 22, &v),
                "onlineLimit rejects unknown key");
    ASSERT_TRUE(!sh_online_limit_parse("{\"limit\":10,\"limit\":20}", 23, &v),
                "onlineLimit rejects duplicate key");
    ASSERT_TRUE(!sh_online_limit_parse("{\"limit\":10.0}", 14, &v),
                "onlineLimit rejects float");
    ASSERT_TRUE(!sh_online_limit_parse("[]", 2, &v),
                "onlineLimit rejects array");

    /* Live filesystem lifecycle in /tmp */
    char path[256];
    snprintf(path, sizeof(path), "/tmp/sh_test_online_limit_%ld.json", (long)getpid());
    unlink(path);

    MaintSpy spy = { 0, false };
    ShOnlineLimit ol;
    ASSERT_TRUE(sh_online_limit_init(&ol, path, 5000, on_maint_spy, &spy), "onlineLimit init");

    /* Missing file initially */
    ASSERT_TRUE(!sh_online_limit_poll(&ol, 1000, true), "missing file initial poll returns false (all 0)");
    ASSERT_EQ_INT(ol.values.limit, 0, "missing file limit==0");

    /* Create valid file with maintenance: 1 */
    ASSERT_TRUE(write_text_file_atomic(path, "{\"limit\":3000,\"maxRoomsPerAddr\":24,\"maintenance\":1}"),
                "create valid limit file");
    ASSERT_TRUE(sh_online_limit_poll(&ol, 6000, false), "poll detects newly created file");
    ASSERT_EQ_INT(ol.values.limit, 3000, "loaded limit==3000");
    ASSERT_EQ_INT(ol.values.max_rooms_per_addr, 24, "loaded maxRoomsPerAddr==24");
    ASSERT_TRUE(ol.values.maintenance, "loaded maintenance==true");
    ASSERT_EQ_INT(spy.calls, 1, "maintenance callback fired once");
    ASSERT_TRUE(spy.last, "maintenance callback received true");

    /* Throttled before poll_ms elapses */
    ASSERT_TRUE(!sh_online_limit_poll(&ol, 7000, false), "poll throttled before poll_ms");

    /* Valid update (new inode via atomic rename) */
    ASSERT_TRUE(write_text_file_atomic(path, "{\"limit\":4500,\"maxRooms\":120,\"maintenance\":0}"),
                "update valid limit file");
    ASSERT_TRUE(sh_online_limit_poll(&ol, 12000, false), "poll detects valid update");
    ASSERT_EQ_INT(ol.values.limit, 4500, "updated limit==4500");
    ASSERT_EQ_INT(ol.values.max_rooms, 120, "updated maxRooms==120");
    ASSERT_EQ_INT(ol.values.max_rooms_per_addr, 0, "omitted cap cleared to 0");
    ASSERT_TRUE(!ol.values.maintenance, "updated maintenance==false");
    ASSERT_EQ_INT(spy.calls, 2, "maintenance callback fired on off transition");
    ASSERT_TRUE(!spy.last, "maintenance callback received false");

    /* Unknown key -> fail closed, preserve ALL previous values! */
    ASSERT_TRUE(write_text_file_atomic(path, "{\"limit\":999,\"unknownKey\":1}"),
                "write file with unknown key");
    ASSERT_TRUE(!sh_online_limit_poll(&ol, 18000, false), "unknown key rejected fail-closed");
    ASSERT_EQ_INT(ol.values.limit, 4500, "preserved limit==4500 on unknown key");
    ASSERT_EQ_INT(ol.values.max_rooms, 120, "preserved maxRooms==120 on unknown key");

    /* Boolean maintenance -> fail closed, preserve ALL previous values! */
    ASSERT_TRUE(write_text_file_atomic(path, "{\"limit\":100,\"maintenance\":true}"),
                "write file with boolean maintenance");
    ASSERT_TRUE(!sh_online_limit_poll(&ol, 24000, false), "boolean maintenance rejected fail-closed");
    ASSERT_EQ_INT(ol.values.limit, 4500, "preserved limit==4500 on boolean maintenance");
    ASSERT_EQ_INT(ol.values.max_rooms, 120, "preserved maxRooms==120 on boolean maintenance");

    /* Unlink -> ENOENT resets ALL values to 0 */
    ASSERT_EQ_INT(unlink(path), 0, "unlink temp limit file");
    ASSERT_TRUE(sh_online_limit_poll(&ol, 30000, false), "ENOENT triggers reset");
    ASSERT_EQ_INT(ol.values.limit, 0, "ENOENT resets limit to 0");
    ASSERT_EQ_INT(ol.values.max_rooms, 0, "ENOENT resets maxRooms to 0");
    ASSERT_TRUE(!ol.values.maintenance, "ENOENT resets maintenance to false");

    /* Second poll while still missing does nothing */
    ASSERT_TRUE(!sh_online_limit_poll(&ol, 36000, false), "repeated ENOENT returns false");
}

/* =========================================================================
 * 5. Identity Cookies (id1.*), Key Rotation & Match Receipts (rc1.*)
 * ========================================================================= */

static void test_identity_and_receipts(void) {
    uint8_t k1[32], k2[32], k3[32];
    for (size_t i = 0; i < 32; i++) {
        k1[i] = (uint8_t)(0x11u + i);
        k2[i] = (uint8_t)(0x55u + i);
        k3[i] = (uint8_t)(0x99u + i);
    }

    /* Keyring file parser */
    char k1_b64[64], k2_b64[64];
    sh_b64url_encode(k1, 32, k1_b64, sizeof(k1_b64));
    sh_b64url_encode(k2, 32, k2_b64, sizeof(k2_b64));
    char ring_txt[256];
    snprintf(ring_txt, sizeof(ring_txt), "# comment\n\nk2 %s\nk1 %s\n", k2_b64, k1_b64);
    ShKeyring parsed_ring;
    ASSERT_TRUE(sh_keyring_parse(&parsed_ring, ring_txt, strlen(ring_txt)),
                "keyring parse 2 generations");
    ASSERT_EQ_INT(parsed_ring.count, 2, "parsed keyring has 2 keys");
    ASSERT_STR_EQ(parsed_ring.gens[0].label, "k2", "first key is active signing key");
    ASSERT_STR_EQ(parsed_ring.gens[1].label, "k1", "second key is previous key");

    /* Reject 3 generations */
    char ring_txt3[384];
    snprintf(ring_txt3, sizeof(ring_txt3), "k3 %s\nk2 %s\nk1 %s\n", k2_b64, k1_b64, k1_b64);
    ASSERT_TRUE(!sh_keyring_parse(&parsed_ring, ring_txt3, strlen(ring_txt3)),
                "keyring parse rejects > 2 generations");

    /* Identity issue + 2-key rotation preserving sub! */
    ShKeyring id_ring;
    ASSERT_TRUE(sh_keyring_init(&id_ring, "gen1", k1, sizeof(k1)), "id keyring init gen1");

    int64_t t0 = INT64_C(1700000000000);
    ShIdentity id1;
    ASSERT_TRUE(sh_identity_issue(&id_ring, NULL, t0, NULL, &id1), "identity issue gen1");
    ASSERT_STR_EQ(id1.k, "gen1", "id1 signed with gen1");
    ASSERT_EQ_INT(strlen(id1.id), 22, "id1.id is 22 chars");
    ASSERT_EQ_INT(strlen(id1.sub), 22, "id1.sub is 22 chars");

    ShIdentity ver1;
    ASSERT_TRUE(sh_identity_verify(&id_ring, id1.token, strlen(id1.token), t0 + 1000, &ver1),
                "id1 verifies under gen1");
    ASSERT_STR_EQ(ver1.sub, id1.sub, "verified sub matches");

    /* Future skew: iat <= now + 60000 allowed, 60001 rejected */
    ASSERT_TRUE(sh_identity_verify(&id_ring, id1.token, strlen(id1.token), t0 - 60000, NULL),
                "id1 accepts iat == now + 60000");
    ASSERT_TRUE(!sh_identity_verify(&id_ring, id1.token, strlen(id1.token), t0 - 60001, NULL),
                "id1 rejects iat == now + 60001");

    /* Rotate to gen2 (gen1 remains previous) */
    ASSERT_TRUE(sh_keyring_rotate(&id_ring, "gen2", k2, sizeof(k2)), "rotate keyring to gen2");
    ASSERT_TRUE(sh_identity_verify(&id_ring, id1.token, strlen(id1.token), t0 + 5000, &ver1),
                "gen1 token still verifies after rotation to gen2");

    /* Re-sign / refresh under gen2 -> sub MUST be preserved identically! */
    ShIdentity id2;
    ASSERT_TRUE(sh_identity_issue(&id_ring, &ver1, t0 + 5000, NULL, &id2),
                "re-sign identity under gen2");
    ASSERT_STR_EQ(id2.k, "gen2", "refreshed token uses gen2");
    ASSERT_STR_EQ(id2.id, id1.id, "refreshed token preserves id");
    ASSERT_STR_EQ(id2.sub, id1.sub, "refreshed token preserves sub across key rotation!");
    ASSERT_TRUE(sh_identity_verify(&id_ring, id2.token, strlen(id2.token), t0 + 6000, NULL),
                "gen2 refreshed token verifies");

    /* Rotate again to gen3 -> gen1 evicted, gen2 still valid */
    ASSERT_TRUE(sh_keyring_rotate(&id_ring, "gen3", k3, sizeof(k3)), "rotate keyring to gen3");
    ASSERT_TRUE(!sh_identity_verify(&id_ring, id1.token, strlen(id1.token), t0 + 7000, NULL),
                "gen1 token rejected after 2nd rotation");
    ASSERT_TRUE(sh_identity_verify(&id_ring, id2.token, strlen(id2.token), t0 + 7000, NULL),
                "gen2 token still valid after rotation to gen3");

    /* Match receipts (rc1.*, exact 15 fields) */
    ShKeyring rc_ring;
    ASSERT_TRUE(sh_keyring_init(&rc_ring, "r1", k1, sizeof(k1)), "receipt keyring init");

    ShReceipt in_rc;
    memset(&in_rc, 0, sizeof(in_rc));
    memcpy(in_rc.sub, id1.sub, 23);
    strcpy(in_rc.mode, "coop");
    strcpy(in_rc.diff, "ABYSS");
    strcpy(in_rc.ver, "act3autochess@r46");
    in_rc.w = 1;
    in_rc.rp = 18;
    in_rc.tr = 12;
    in_rc.ai = 0;
    in_rc.mod = 0;
    in_rc.elo = 1;

    char rc_str[SH_RECEIPT_MAX_LEN + 1];
    size_t rc_len = sh_receipt_issue(&rc_ring, &in_rc, t0, rc_str, sizeof(rc_str));
    ASSERT_TRUE(rc_len > 80 && rc_len <= SH_RECEIPT_MAX_LEN, "receipt issue produces valid rc1.*");

    /* Count exact 14 dots -> 15 fields */
    int dots = 0;
    for (size_t i = 0; i < rc_len; i++) if (rc_str[i] == '.') dots++;
    ASSERT_EQ_INT(dots, 14, "rc1.* has exact 15 dot-separated fields");

    ShReceipt out_rc;
    ASSERT_TRUE(sh_receipt_verify(&rc_ring, rc_str, rc_len, t0 + 1000, &out_rc),
                "rc1.* verifies under r1");
    ASSERT_STR_EQ(out_rc.k, "r1", "receipt k==r1");
    ASSERT_STR_EQ(out_rc.sub, id1.sub, "receipt sub matches");
    ASSERT_EQ_INT(strlen(out_rc.rec), 16, "receipt rec is 16 chars");
    ASSERT_STR_EQ(out_rc.mode, "coop", "receipt mode==coop");
    ASSERT_STR_EQ(out_rc.diff, "ABYSS", "receipt diff==ABYSS");
    ASSERT_STR_EQ(out_rc.ver, "act3autochess@r46", "receipt ver matches");
    ASSERT_EQ_INT(out_rc.w, 1, "receipt w==1");
    ASSERT_EQ_INT(out_rc.rp, 18, "receipt rp==18");
    ASSERT_EQ_INT(out_rc.tr, 12, "receipt tr==12");
    ASSERT_EQ_INT(out_rc.ai, 0, "receipt ai==0");
    ASSERT_EQ_INT(out_rc.mod, 0, "receipt mod==0");
    ASSERT_EQ_INT(out_rc.elo, 1, "receipt elo==1");
    ASSERT_EQ_INT(out_rc.at, t0, "receipt at matches");

    /* Tamper receipt rejected */
    char rc_bad[SH_RECEIPT_MAX_LEN + 1];
    memcpy(rc_bad, rc_str, rc_len + 1);
    char *p_elo = strstr(rc_bad, ".18.");
    ASSERT_TRUE(p_elo != NULL, "found rp in receipt");
    p_elo[1] = '9';
    ASSERT_TRUE(!sh_receipt_verify(&rc_ring, rc_bad, rc_len, t0 + 1000, NULL),
                "tampered receipt rejected");

    /* Key rotation accepts r1 receipt under (r2, r1) */
    ASSERT_TRUE(sh_keyring_rotate(&rc_ring, "r2", k2, sizeof(k2)), "rotate receipt keyring");
    ASSERT_TRUE(sh_receipt_verify(&rc_ring, rc_str, rc_len, t0 + 2000, NULL),
                "r1 receipt verifies after rotation to r2");

    /* Future timestamp > 60000ms rejected */
    ASSERT_TRUE(!sh_receipt_verify(&rc_ring, rc_str, rc_len, t0 - 60001, NULL),
                "receipt rejects future at > now + 60000");
}

/* =========================================================================
 * 6. 24 KiB Cluster Receipt Chunker (end.chunk / end.commit)
 * ========================================================================= */

static void test_receipt_chunker(void) {
    /* Construct 60,000-byte valid UTF-8 JSON-like receipt DTO (3 parts: 24576 + 24576 + 10848) */
    const size_t payload_len = 60000u;
    uint8_t *payload = (uint8_t *)malloc(payload_len);
    ASSERT_TRUE(payload != NULL, "alloc test payload");
    for (size_t i = 0; i < payload_len; i++) {
        payload[i] = (uint8_t)('a' + (i % 26u));
    }

    ShReceiptChunkMeta meta;
    ASSERT_TRUE(sh_receipt_chunker_prepare("asgn-500", "ng-1", 7, payload, payload_len, &meta),
                "chunker prepare 60 KiB payload");
    ASSERT_EQ_INT(meta.parts, 3, "60000 B splits into exact 3 x 24 KiB parts");
    ASSERT_EQ_INT(meta.total_bytes, 60000, "meta total_bytes == 60000");
    ASSERT_EQ_INT(strlen(meta.sha256), 64, "meta sha256 is 64 hex chars");

    ShReceiptChunker sink;
    ASSERT_TRUE(sh_receipt_chunker_init(&sink, 15000, 1024, 0), "chunker sink init");

    char slice_b64[SH_RECEIPT_CHUNK_B64_MAX + 1];
    int64_t t0 = INT64_C(1700000000000);

    /* Send parts out of order: part 2, part 0, premature commit, part 1 */
    size_t s2 = sh_receipt_chunker_slice(payload, payload_len, 2, slice_b64, sizeof(slice_b64));
    ASSERT_EQ_INT(s2, sh_b64url_encoded_len(60000u - 2u * 24576u), "part 2 b64url length exact");
    ASSERT_EQ_INT(sh_receipt_chunker_put_chunk(&sink, "node-1", &meta, 2, slice_b64, s2, t0),
                  SH_CHUNK_OK, "put part 2 OK");

    /* Idempotent duplicate of part 2 */
    ASSERT_EQ_INT(sh_receipt_chunker_put_chunk(&sink, "node-1", &meta, 2, slice_b64, s2, t0 + 10),
                  SH_CHUNK_DUPLICATE, "duplicate part 2 returns SH_CHUNK_DUPLICATE");

    /* Conflicting data for part 2 */
    char bad_slice[SH_RECEIPT_CHUNK_B64_MAX + 1];
    memcpy(bad_slice, slice_b64, s2 + 1);
    bad_slice[0] = (bad_slice[0] == 'A') ? 'B' : 'A';
    ASSERT_EQ_INT(sh_receipt_chunker_put_chunk(&sink, "node-1", &meta, 2, bad_slice, s2, t0 + 20),
                  SH_CHUNK_CONFLICT, "conflicting part 2 returns SH_CHUNK_CONFLICT");

    /* Premature commit before all parts arrive */
    ASSERT_EQ_INT(sh_receipt_chunker_commit(&sink, "node-1", &meta, t0 + 30, NULL, 0, NULL),
                  SH_CHUNK_NOT_READY, "premature commit returns SH_CHUNK_NOT_READY");

    /* Send part 0 and part 1 */
    size_t s0 = sh_receipt_chunker_slice(payload, payload_len, 0, slice_b64, sizeof(slice_b64));
    ASSERT_EQ_INT(s0, SH_RECEIPT_CHUNK_B64_MAX, "full 24 KiB chunk encodes to 32768 b64url chars");
    ASSERT_EQ_INT(sh_receipt_chunker_put_chunk(&sink, "node-1", &meta, 0, slice_b64, s0, t0 + 40),
                  SH_CHUNK_OK, "put part 0 OK");

    size_t s1 = sh_receipt_chunker_slice(payload, payload_len, 1, slice_b64, sizeof(slice_b64));
    ASSERT_EQ_INT(sh_receipt_chunker_put_chunk(&sink, "node-1", &meta, 1, slice_b64, s1, t0 + 50),
                  SH_CHUNK_OK, "put part 1 OK");

    size_t buf_bytes = 0;
    uint32_t rec_cnt = 0, tomb_cnt = 0;
    sh_receipt_chunker_stats(&sink, &buf_bytes, &rec_cnt, &tomb_cnt);
    ASSERT_EQ_INT(buf_bytes, 60000, "buffered bytes reserved == 60000");
    ASSERT_EQ_INT(rec_cnt, 1, "1 receiving record");
    ASSERT_EQ_INT(tomb_cnt, 0, "0 tombstones before commit");

    /* Commit & verify byte-exact reassembly */
    uint8_t *assembled = (uint8_t *)malloc(payload_len);
    size_t out_len = 0;
    ASSERT_EQ_INT(sh_receipt_chunker_commit(&sink, "node-1", &meta, t0 + 100,
                                            assembled, payload_len, &out_len),
                  SH_CHUNK_OK, "commit succeeds");
    ASSERT_EQ_INT(out_len, payload_len, "assembled length == 60000");
    ASSERT_TRUE(memcmp(assembled, payload, payload_len) == 0, "assembled payload byte-identical");

    sh_receipt_chunker_stats(&sink, &buf_bytes, &rec_cnt, &tomb_cnt);
    ASSERT_EQ_INT(buf_bytes, 0, "buffered bytes freed after commit");
    ASSERT_EQ_INT(rec_cnt, 0, "0 receiving records after commit");
    ASSERT_EQ_INT(tomb_cnt, 1, "1 tombstone after commit");

    /* Idempotent retry of commit hits tombstone */
    ASSERT_EQ_INT(sh_receipt_chunker_commit(&sink, "node-1", &meta, t0 + 500, NULL, 0, NULL),
                  SH_CHUNK_DUPLICATE, "idempotent commit retry returns SH_CHUNK_DUPLICATE");

    /* Tombstone expires after ttl_ms = 15000 */
    sh_receipt_chunker_sweep(&sink, t0 + 100 + 15000);
    sh_receipt_chunker_stats(&sink, &buf_bytes, &rec_cnt, &tomb_cnt);
    ASSERT_EQ_INT(tomb_cnt, 0, "tombstone expired and swept after 15000ms");

    /* SHA-256 tamper rejection on commit */
    ShReceiptChunkMeta bad_meta = meta;
    strcpy(bad_meta.assignment_id, "asgn-tamper");
    bad_meta.sha256[0] = (bad_meta.sha256[0] == 'a') ? 'b' : 'a';
    for (uint32_t i = 0; i < bad_meta.parts; i++) {
        size_t sl = sh_receipt_chunker_slice(payload, payload_len, i, slice_b64, sizeof(slice_b64));
        ASSERT_EQ_INT(sh_receipt_chunker_put_chunk(&sink, "node-1", &bad_meta, i, slice_b64, sl, t0 + 20000),
                      SH_CHUNK_OK, "tamper-test chunk accepted");
    }
    ASSERT_EQ_INT(sh_receipt_chunker_commit(&sink, "node-1", &bad_meta, t0 + 20100,
                                            assembled, payload_len, &out_len),
                  SH_CHUNK_BAD_REQUEST, "SHA-256 mismatch rejected on commit");
    sh_receipt_chunker_stats(&sink, &buf_bytes, &rec_cnt, &tomb_cnt);
    ASSERT_EQ_INT(buf_bytes, 0, "tampered record discarded and memory freed");
    ASSERT_EQ_INT(rec_cnt, 0, "no receiving record left after tamper rejection");

    /* Invalid UTF-8 rejected on commit even if SHA-256 matches */
    uint8_t bad_utf8[16];
    memset(bad_utf8, 'x', sizeof(bad_utf8));
    bad_utf8[4] = 0xFFu;
    ShReceiptChunkMeta u_meta;
    memset(&u_meta, 0, sizeof(u_meta));
    strcpy(u_meta.assignment_id, "asgn-badutf8");
    strcpy(u_meta.node_generation, "ng-1");
    u_meta.actor_generation = 1;
    u_meta.parts = 1;
    u_meta.total_bytes = sizeof(bad_utf8);
    uint8_t u_hash[32];
    sh_sha256(bad_utf8, sizeof(bad_utf8), u_hash);
    sh_hex_encode(u_hash, 32, u_meta.sha256, sizeof(u_meta.sha256));
    size_t u_b64 = sh_b64url_encode(bad_utf8, sizeof(bad_utf8), slice_b64, sizeof(slice_b64));
    ASSERT_EQ_INT(sh_receipt_chunker_put_chunk(&sink, "node-1", &u_meta, 0, slice_b64, u_b64, t0 + 21000),
                  SH_CHUNK_OK, "bad-utf8 chunk stored before commit");
    ASSERT_EQ_INT(sh_receipt_chunker_commit(&sink, "node-1", &u_meta, t0 + 21100, NULL, 0, NULL),
                  SH_CHUNK_BAD_REQUEST, "invalid UTF-8 rejected on commit");

    free(assembled);
    free(payload);
    sh_receipt_chunker_destroy(&sink);
}

/* =========================================================================
 * Main
 * ========================================================================= */

int main(void) {
    test_sha256_fips_vectors();
    test_hmac_sha256_rfc4231();
    test_b64url_ct_and_rng();
    test_admission_tickets();
    test_rpc_and_link_auth();
    test_online_limit();
    test_identity_and_receipts();
    test_receipt_chunker();

    printf("test_cluster: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
