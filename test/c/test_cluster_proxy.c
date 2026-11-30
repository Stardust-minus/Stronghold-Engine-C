#define _GNU_SOURCE

#include "stronghold/sh_cluster_proxy.h"
#include "stronghold/sh_server.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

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
    long long _va = (long long)(a); \
    long long _vb = (long long)(b); \
    if (_va == _vb) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s (got=%lld expected=%lld)\n", \
                __FILE__, __LINE__, (msg), _va, _vb); \
    } \
} while (0)

#define ASSERT_STR_EQ(a, b, msg) do { \
    const char *_sa = (a); \
    const char *_sb = (b); \
    if (_sa && _sb && strcmp(_sa, _sb) == 0) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s (got='%s' expected='%s')\n", \
                __FILE__, __LINE__, (msg), _sa ? _sa : "(null)", _sb ? _sb : "(null)"); \
    } \
} while (0)

#define ASSERT_STR_CONTAINS(hay, needle, msg) do { \
    const char *_h = (hay); \
    const char *_n = (needle); \
    if (_h && _n && strstr(_h, _n) != NULL) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s (missing '%s' in '%s')\n", \
                __FILE__, __LINE__, (msg), _n ? _n : "(null)", _h ? _h : "(null)"); \
    } \
} while (0)

static void *server_thread_fn(void *arg) {
    ShServer *srv = (ShServer *)arg;
    (void)sh_server_run(srv);
    return NULL;
}

/* =========================================================================
 * Test 1: Chunked HTTP/1.1 Transfer-Encoding & Key Derivation Unit Tests
 * ========================================================================= */

typedef struct ChunkedMockArgs {
    int listen_fd;
} ChunkedMockArgs;

static void *chunked_mock_server_fn(void *arg) {
    ChunkedMockArgs *a = (ChunkedMockArgs *)arg;
    int cfd = accept(a->listen_fd, NULL, NULL);
    if (cfd >= 0) {
        char req_buf[2048];
        (void)recv(cfd, req_buf, sizeof(req_buf), 0);
        const char *resp =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: application/json\r\n"
            "Transfer-Encoding: chunked\r\n"
            "Connection: close\r\n\r\n"
            "a;ext=1\r\n"
            "{\"ok\":true\r\n"
            "11\r\n"
            ",\"chunked\":12345}\r\n"
            "0\r\n\r\n";
        (void)send(cfd, resp, strlen(resp), MSG_NOSIGNAL);
        close(cfd);
    }
    return NULL;
}

static void test_chunked_rpc_and_key_derivation(void) {
    /* Verify key derivation for short, medium, and long secrets */
    uint8_t k1[SH_SHA256_BLOCK_SIZE], k2[SH_SHA256_BLOCK_SIZE];
    size_t l1 = 0u, l2 = 0u;
    ASSERT_TRUE(sh_cluster_derive_key("short-secret", k1, &l1), "derive short secret");
    ASSERT_EQ_INT(l1, SH_SHA256_DIGEST_SIZE, "short secret hashes to 32 bytes");

    const char *exact40 = "0123456789abcdef0123456789abcdef_exact40";
    ASSERT_TRUE(sh_cluster_derive_key(exact40, k2, &l2), "derive 40-byte secret");
    ASSERT_EQ_INT(l2, strlen(exact40), "40-byte secret kept verbatim");
    ASSERT_TRUE(memcmp(k2, exact40, l2) == 0, "40-byte secret bytes match");

    /* Start ephemeral loopback mock server returning Transfer-Encoding: chunked */
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_TRUE(lfd >= 0, "mock chunked socket created");
    int one = 1;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    ASSERT_EQ_INT(bind(lfd, (struct sockaddr *)&addr, sizeof(addr)), 0, "mock chunked bind");
    ASSERT_EQ_INT(listen(lfd, 4), 0, "mock chunked listen");
    socklen_t alen = sizeof(addr);
    ASSERT_EQ_INT(getsockname(lfd, (struct sockaddr *)&addr, &alen), 0, "mock chunked getsockname");
    uint16_t port = ntohs(addr.sin_port);

    ChunkedMockArgs margs = { lfd };
    pthread_t mth;
    ASSERT_EQ_INT(pthread_create(&mth, NULL, chunked_mock_server_fn, &margs), 0, "mock chunked thread");

    ShRpcAuth auth;
    ASSERT_TRUE(sh_rpc_auth_init(&auth, k2, l2, "mock-node",
                                 SH_RPC_DEFAULT_MAX_AGE_MS,
                                 SH_RPC_DEFAULT_MAX_FUTURE_MS, 64u),
                "mock rpc auth init");

    char body_out[256];
    ShClusterRpcResponse rpc_resp;
    const char *req_json = "{\"method\":\"health\"}";
    ShClusterProxyStatus st = sh_cluster_rpc_call(
        "127.0.0.1", port, SH_RPC_PATH, &auth,
        req_json, strlen(req_json), 2000,
        body_out, sizeof(body_out), &rpc_resp);
    ASSERT_EQ_INT(st, SH_CPROXY_OK, "chunked rpc call succeeded");
    ASSERT_EQ_INT(rpc_resp.http_status, 200, "chunked rpc status 200");
    ASSERT_TRUE(!rpc_resp.truncated, "chunked rpc not truncated");
    ASSERT_STR_EQ(body_out, "{\"ok\":true,\"chunked\":12345}", "chunked body reassembled accurately");

    pthread_join(mth, NULL);
    close(lfd);
    sh_rpc_auth_destroy(&auth);
}

/* =========================================================================
 * Test 2: Full Live 3-Node Pure-C23 Loopback Cluster E2E
 *         (1 coordinator + 2 game-nodes + ShClusterRouter + Link + Game WS)
 * ========================================================================= */

typedef struct CoordLinkObserver {
    _Atomic uint32_t open_count;
    _Atomic uint32_t data_count;
    _Atomic uint32_t close_count;
    _Atomic uint32_t last_conn_id;
} CoordLinkObserver;

static void on_coord_cluster_frame(
    ShServer *srv,
    uint32_t conn_id,
    const ShLinkDecoded *dec,
    const ShLinkFanoutTarget *targets,
    void *user_data)
{
    (void)srv;
    (void)conn_id;
    (void)targets;
    CoordLinkObserver *obs = (CoordLinkObserver *)user_data;
    if (!obs || !dec) return;
    atomic_store(&obs->last_conn_id, dec->conn_id);
    if (dec->op == SH_LINK_OP_OPEN) {
        atomic_fetch_add(&obs->open_count, 1u);
    } else if (dec->op == SH_LINK_OP_DATA) {
        atomic_fetch_add(&obs->data_count, 1u);
    } else if (dec->op == SH_LINK_OP_CLOSE) {
        atomic_fetch_add(&obs->close_count, 1u);
    }
}

static bool wait_for_frame_type(
    ShClusterGameConn *gc,
    const char *want_type,
    const char *want_substr,
    char *out_buf,
    size_t out_cap,
    int max_frames)
{
    for (int i = 0; i < max_frames; i++) {
        size_t len = 0u;
        if (sh_cluster_game_recv(gc, out_buf, out_cap, &len, 3000) != SH_CPROXY_OK) {
            return false;
        }
        char needle[96];
        snprintf(needle, sizeof(needle), "\"t\":\"%s\"", want_type);
        if (strstr(out_buf, needle) != NULL &&
            (!want_substr || strstr(out_buf, want_substr) != NULL)) {
            return true;
        }
    }
    return false;
}

static void test_three_node_live_cluster_e2e(void) {
    static const char CLUSTER_SECRET[] = "stronghold_prod_cluster_secret_0123456789abcdef";
    static const char WRONG_SECRET[]   = "wrong_prod_cluster_secret_9876543210fedcba000000";

    CoordLinkObserver obs;
    atomic_init(&obs.open_count, 0u);
    atomic_init(&obs.data_count, 0u);
    atomic_init(&obs.close_count, 0u);
    atomic_init(&obs.last_conn_id, 0u);

    /* 1. Spawn Coordinator */
    ShServerConfig coord_cfg;
    sh_server_config_default(&coord_cfg);
    coord_cfg.port = 0;
    coord_cfg.bind_loopback = true;
    coord_cfg.role = SH_ROLE_COORDINATOR;
    coord_cfg.node_id = "coordinator-1";
    coord_cfg.cluster_secret = CLUSTER_SECRET;
    coord_cfg.max_conns = 64;
    coord_cfg.on_cluster_frame = on_coord_cluster_frame;
    coord_cfg.user_data = &obs;

    ShServer *coord_srv = sh_server_create(&coord_cfg);
    ASSERT_TRUE(coord_srv != NULL && sh_server_listen(coord_srv) == 0, "coordinator started");
    uint16_t coord_port = sh_server_port(coord_srv);
    pthread_t coord_th;
    ASSERT_EQ_INT(pthread_create(&coord_th, NULL, server_thread_fn, coord_srv), 0, "coordinator thread");

    /* 2. Spawn Game-Node 1 */
    ShServerConfig gn1_cfg;
    sh_server_config_default(&gn1_cfg);
    gn1_cfg.port = 0;
    gn1_cfg.bind_loopback = true;
    gn1_cfg.role = SH_ROLE_GAME_NODE;
    gn1_cfg.node_id = "game-node-1";
    gn1_cfg.cluster_secret = CLUSTER_SECRET;
    gn1_cfg.match_tick_ms = 15;
    gn1_cfg.max_conns = 64;

    ShServer *gn1_srv = sh_server_create(&gn1_cfg);
    ASSERT_TRUE(gn1_srv != NULL && sh_server_listen(gn1_srv) == 0, "game-node-1 started");
    uint16_t gn1_port = sh_server_port(gn1_srv);
    pthread_t gn1_th;
    ASSERT_EQ_INT(pthread_create(&gn1_th, NULL, server_thread_fn, gn1_srv), 0, "game-node-1 thread");

    /* 3. Spawn Game-Node 2 */
    ShServerConfig gn2_cfg;
    sh_server_config_default(&gn2_cfg);
    gn2_cfg.port = 0;
    gn2_cfg.bind_loopback = true;
    gn2_cfg.role = SH_ROLE_GAME_NODE;
    gn2_cfg.node_id = "game-node-2";
    gn2_cfg.cluster_secret = CLUSTER_SECRET;
    gn2_cfg.match_tick_ms = 15;
    gn2_cfg.max_conns = 64;

    ShServer *gn2_srv = sh_server_create(&gn2_cfg);
    ASSERT_TRUE(gn2_srv != NULL && sh_server_listen(gn2_srv) == 0, "game-node-2 started");
    uint16_t gn2_port = sh_server_port(gn2_srv);
    pthread_t gn2_th;
    ASSERT_EQ_INT(pthread_create(&gn2_th, NULL, server_thread_fn, gn2_srv), 0, "game-node-2 thread");

    /* 4. Initialize ShClusterRouter and register all 3 nodes */
    ShClusterRouter router;
    ASSERT_TRUE(sh_cluster_router_init(&router, CLUSTER_SECRET, 3000), "router init");

    int32_t coord_idx = sh_cluster_router_add_node(
        &router, SH_CNODE_COORDINATOR, "127.0.0.1", coord_port, "coordinator-1");
    int32_t gn1_idx = sh_cluster_router_add_node(
        &router, SH_CNODE_GAME_NODE, "127.0.0.1", gn1_port, "game-node-1");
    int32_t gn2_idx = sh_cluster_router_add_node(
        &router, SH_CNODE_GAME_NODE, "127.0.0.1", gn2_port, "game-node-2");
    ASSERT_EQ_INT(coord_idx, 0, "registered coordinator at index 0");
    ASSERT_EQ_INT(gn1_idx, 1, "registered game-node-1 at index 1");
    ASSERT_EQ_INT(gn2_idx, 2, "registered game-node-2 at index 2");

    /* 5. Probe all 3 nodes with signed POST /_cluster/rpc {"method":"health"} */
    uint32_t healthy_all = sh_cluster_router_probe_all(&router);
    ASSERT_EQ_INT(healthy_all, 3, "all 3 cluster nodes probed healthy");
    ASSERT_EQ_INT(sh_cluster_router_healthy_count(&router, SH_CNODE_COORDINATOR), 1,
                  "1 healthy coordinator");
    ASSERT_EQ_INT(sh_cluster_router_healthy_count(&router, SH_CNODE_GAME_NODE), 2,
                  "2 healthy game-nodes");

    const ShClusterNode *nc = sh_cluster_router_get_node(&router, (uint32_t)coord_idx);
    const ShClusterNode *n1 = sh_cluster_router_get_node(&router, (uint32_t)gn1_idx);
    const ShClusterNode *n2 = sh_cluster_router_get_node(&router, (uint32_t)gn2_idx);
    ASSERT_TRUE(nc && nc->healthy && nc->last_health_ms > 0, "coordinator health metadata populated");
    ASSERT_TRUE(n1 && n1->healthy && n1->active_matches == 0u, "game-node-1 starts with 0 matches");
    ASSERT_TRUE(n2 && n2->healthy && n2->active_matches == 0u, "game-node-2 starts with 0 matches");

    /* 6. Verify wrong secret is rejected with 401 */
    ShClusterRouter bad_router;
    ASSERT_TRUE(sh_cluster_router_init(&bad_router, WRONG_SECRET, 2000), "bad-secret router init");
    int32_t bad_cidx = sh_cluster_router_add_node(
        &bad_router, SH_CNODE_COORDINATOR, "127.0.0.1", coord_port, "coordinator-1");
    ASSERT_EQ_INT(sh_cluster_router_probe_node(&bad_router, (uint32_t)bad_cidx), SH_CPROXY_ERR_AUTH,
                  "wrong secret RPC health probe rejected with AUTH error");

    ShClusterLink bad_link;
    ASSERT_EQ_INT(sh_cluster_router_connect_coordinator_link(&bad_router, (uint32_t)bad_cidx, &bad_link),
                  SH_CPROXY_ERR_AUTH, "wrong secret /_cluster/link rejected with AUTH error");
    sh_cluster_router_destroy(&bad_router);

    /* 7. Least-loaded game-node selection + signed POST /_cluster/rpc/prepare #1 -> game-node-1 */
    ShClusterProxyPrepareReq prep1;
    memset(&prep1, 0, sizeof(prep1));
    prep1.match_id = 1001u;
    prep1.session_id = "player-alpha";
    prep1.player_name = "Alpha";
    prep1.mode = "solo";
    prep1.difficulty = "NORMAL";
    prep1.max_rounds = 1;
    prep1.boss_round = 0;
    prep1.has_boss_round = true;

    ShClusterHandoff ho1;
    ASSERT_EQ_INT(sh_cluster_router_prepare_match(&router, &prep1, &ho1), SH_CPROXY_OK,
                  "prepare #1 succeeded");
    ASSERT_STR_EQ(ho1.node_id, "game-node-1", "prepare #1 picked game-node-1");
    ASSERT_EQ_INT(ho1.port, gn1_port, "prepare #1 returned game-node-1 port");
    ASSERT_EQ_INT(ho1.match_id, 1001, "prepare #1 returned matchId 1001");
    ASSERT_TRUE(strlen(ho1.ticket) > 40u, "prepare #1 returned signed admission ticket");
    ASSERT_TRUE(strlen(ho1.room_code) == 4u, "prepare #1 returned 4-char roomCode");

    /* 8. Prepare #2 must pick least-loaded game-node-2 (0 matches < 1 match on game-node-1) */
    ShClusterProxyPrepareReq prep2;
    memset(&prep2, 0, sizeof(prep2));
    prep2.match_id = 1002u;
    prep2.session_id = "player-beta";
    prep2.player_name = "Beta";
    prep2.mode = "solo";
    prep2.difficulty = "NORMAL";
    prep2.max_rounds = 1;
    prep2.boss_round = 0;
    prep2.has_boss_round = true;

    ShClusterHandoff ho2;
    ASSERT_EQ_INT(sh_cluster_router_prepare_match(&router, &prep2, &ho2), SH_CPROXY_OK,
                  "prepare #2 succeeded");
    ASSERT_STR_EQ(ho2.node_id, "game-node-2", "prepare #2 balanced onto least-loaded game-node-2");
    ASSERT_EQ_INT(ho2.port, gn2_port, "prepare #2 returned game-node-2 port");
    ASSERT_EQ_INT(ho2.match_id, 1002, "prepare #2 returned matchId 1002");
    ASSERT_TRUE(strlen(ho2.ticket) > 40u, "prepare #2 returned signed admission ticket");

    /* 9. Prepare #3 explicitly targeting game-node-1 -> creates load imbalance (2 vs 1) */
    ShClusterProxyPrepareReq prep3;
    memset(&prep3, 0, sizeof(prep3));
    prep3.match_id = 1003u;
    prep3.session_id = "player-gamma";
    prep3.mode = "solo";
    prep3.preferred_node_id = "game-node-1";
    ShClusterHandoff ho3;
    ASSERT_EQ_INT(sh_cluster_router_prepare_match(&router, &prep3, &ho3), SH_CPROXY_OK,
                  "prepare #3 targeted game-node-1");
    ASSERT_STR_EQ(ho3.node_id, "game-node-1", "prepare #3 honored preferred_node_id");

    /* Re-probe real activeMatches from both game-nodes and confirm least-loaded selection */
    ASSERT_EQ_INT(sh_cluster_router_probe_all(&router), 3, "re-probe all 3 nodes healthy");
    ASSERT_EQ_INT(sh_cluster_router_get_node(&router, (uint32_t)gn1_idx)->active_matches, 2,
                  "game-node-1 reports 2 activeMatches via signed health RPC");
    ASSERT_EQ_INT(sh_cluster_router_get_node(&router, (uint32_t)gn2_idx)->active_matches, 1,
                  "game-node-2 reports 1 activeMatches via signed health RPC");

    uint32_t least_idx = 0u;
    ASSERT_EQ_INT(sh_cluster_router_select_game_node(&router, &least_idx), SH_CPROXY_OK,
                  "select_game_node succeeded");
    ASSERT_EQ_INT(least_idx, gn2_idx, "least-loaded selection strictly chose game-node-2 (1 < 2)");

    /* 10. Game-Node Ticket Bind WS Client on game-node-2 (handoff #2) */
    ShClusterGameConn bad_gc;
    ShClusterBindInfo bad_info;
    ASSERT_EQ_INT(sh_cluster_game_connect_and_bind(
                      &bad_gc, ho2.host, ho2.port, "invalid.ticket.value", 3000, &bad_info),
                  SH_CPROXY_ERR_BIND, "bad ticket rejected by game-node");
    ASSERT_STR_EQ(bad_info.err_code, "ERR.BAD_TICKET", "bad ticket reported ERR.BAD_TICKET");

    ShClusterGameConn gc;
    ShClusterBindInfo binfo;
    ASSERT_EQ_INT(sh_cluster_game_connect_and_bind(
                      &gc, ho2.host, ho2.port, ho2.ticket, 3000, &binfo),
                  SH_CPROXY_OK, "sh_cluster_game_connect_and_bind succeeded on game-node-2");
    ASSERT_TRUE(binfo.bound && binfo.started, "received cluster.bound + cluster.started");
    ASSERT_EQ_INT(binfo.match_id, 1002, "bound matchId == 1002");
    ASSERT_EQ_INT(binfo.seat, 0, "bound seat == 0");

    /* Verify live m.public + m.private frames arrive intact after bind */
    char frame_buf[65536];
    ASSERT_TRUE(wait_for_frame_type(&gc, "m.public", "\"phase\":\"INFO_CHECK\"",
                                    frame_buf, sizeof(frame_buf), 16),
                "received live m.public (INFO_CHECK) from game-node-2");
    ASSERT_TRUE(wait_for_frame_type(&gc, "m.private", "\"seat\":0",
                                    frame_buf, sizeof(frame_buf), 16),
                "received live m.private (seat 0) from game-node-2");

    /* Relay live gameplay command over bound WS and receive ok acknowledgement */
    const char *pick_cmd = "{\"t\":\"g.pickBand\",\"band\":0,\"rid\":42}";
    ASSERT_EQ_INT(sh_cluster_game_send(&gc, pick_cmd, strlen(pick_cmd), 3000), SH_CPROXY_OK,
                  "sent g.pickBand over bound game-node WS");
    ASSERT_TRUE(wait_for_frame_type(&gc, "ok", "\"rid\":42", frame_buf, sizeof(frame_buf), 16),
                "received live ok ack for g.pickBand from game-node-2");

    /* Replay bind with same ticket must fail */
    ShClusterGameConn dup_gc;
    ShClusterBindInfo dup_info;
    ASSERT_EQ_INT(sh_cluster_game_connect_and_bind(
                      &dup_gc, ho2.host, ho2.port, ho2.ticket, 3000, &dup_info),
                  SH_CPROXY_ERR_BIND, "duplicate ticket bind rejected");
    sh_cluster_game_close(&gc);

    /* 11. Coordinator Binary Mux Link Client (/_cluster/link) */
    ShClusterLink link;
    ASSERT_EQ_INT(sh_cluster_router_connect_coordinator_link(&router, (uint32_t)coord_idx, &link),
                  SH_CPROXY_OK, "sh_cluster_link_connect succeeded with mutual auth");
    ASSERT_TRUE(link.connected && strlen(link.peer_proof) == 64u,
                "coordinator 101 X-Ark-Cluster-Link-Proof verified");

    ASSERT_EQ_INT(sh_cluster_link_send_open(
                      &link, 77u, "127.0.0.1", "http://localhost", "http", NULL, 3000),
                  SH_CPROXY_OK, "sent binary SH_LINK_OP_OPEN (conn_id=77)");

    const char *ping_json = "{\"t\":\"ping\",\"rid\":99}";
    ASSERT_EQ_INT(sh_cluster_link_send_data(
                      &link, 77u, (const uint8_t *)ping_json, strlen(ping_json), 3000),
                  SH_CPROXY_OK, "sent binary SH_LINK_OP_DATA ping (conn_id=77)");

    uint8_t mux_rx[2048];
    size_t mux_rx_len = 0u;
    ShLinkDecoded dec;
    ShLinkFanoutTarget targs[4];
    ASSERT_EQ_INT(sh_cluster_link_recv(
                      &link, mux_rx, sizeof(mux_rx), &mux_rx_len, &dec, targs, 4u, 3000),
                  SH_CPROXY_OK, "received binary mux pong frame from coordinator");
    ASSERT_EQ_INT(dec.op, SH_LINK_OP_DATA, "coordinator reply op == SH_LINK_OP_DATA");
    ASSERT_EQ_INT(dec.conn_id, 77, "coordinator reply conn_id == 77");

    char pong_str[512];
    size_t cp = (dec.data_len < sizeof(pong_str) - 1u) ? dec.data_len : (sizeof(pong_str) - 1u);
    memcpy(pong_str, dec.data_ptr, cp);
    pong_str[cp] = '\0';
    ASSERT_STR_CONTAINS(pong_str, "\"t\":\"pong\"", "binary mux reply contains pong");
    ASSERT_STR_CONTAINS(pong_str, "\"rid\":99", "binary mux reply echoed rid 99");
    ASSERT_STR_CONTAINS(pong_str, "\"loadState\":\"normal\"", "binary mux reply includes loadState");

    /* Send SH_LINK_OP_CLOSE and close link cleanly */
    const char *close_rsn = "bye";
    ASSERT_EQ_INT(sh_cluster_link_send_close(
                      &link, 77u, 1000u, (const uint8_t *)close_rsn, strlen(close_rsn), 3000),
                  SH_CPROXY_OK, "sent binary SH_LINK_OP_CLOSE");

    /* Wait briefly for coordinator reactor to process SH_LINK_OP_CLOSE callback */
    for (int w = 0; w < 50 && atomic_load(&obs.close_count) == 0u; w++) {
        struct timespec ts = { 0, 5000000L };
        nanosleep(&ts, NULL);
    }
    ASSERT_TRUE(atomic_load(&obs.open_count) >= 1u, "coordinator observed SH_LINK_OP_OPEN");
    ASSERT_TRUE(atomic_load(&obs.data_count) >= 1u, "coordinator observed SH_LINK_OP_DATA");
    ASSERT_TRUE(atomic_load(&obs.close_count) >= 1u, "coordinator observed SH_LINK_OP_CLOSE");
    ASSERT_EQ_INT(atomic_load(&obs.last_conn_id), 77, "coordinator observed conn_id 77");
    sh_cluster_link_close(&link);

    /* 12. Node failover check: stop game-node-2, re-probe, verify router routes to game-node-1 */
    sh_server_stop(gn2_srv);
    pthread_join(gn2_th, NULL);
    sh_server_destroy(gn2_srv);
    gn2_srv = NULL;

    ASSERT_EQ_INT(sh_cluster_router_probe_all(&router), 2, "probe_all detects game-node-2 offline");
    ASSERT_TRUE(!sh_cluster_router_get_node(&router, (uint32_t)gn2_idx)->healthy,
                "game-node-2 marked unhealthy");
    ASSERT_EQ_INT(sh_cluster_router_healthy_count(&router, SH_CNODE_GAME_NODE), 1,
                  "1 healthy game-node remains");

    ShClusterProxyPrepareReq prep4;
    memset(&prep4, 0, sizeof(prep4));
    prep4.match_id = 1004u;
    prep4.session_id = "player-failover";
    prep4.mode = "solo";
    ShClusterHandoff ho4;
    ASSERT_EQ_INT(sh_cluster_router_prepare_match(&router, &prep4, &ho4), SH_CPROXY_OK,
                  "failover prepare succeeded on surviving game-node");
    ASSERT_STR_EQ(ho4.node_id, "game-node-1", "failover routed cleanly to game-node-1");

    /* Clean shutdown */
    sh_cluster_router_destroy(&router);

    sh_server_stop(gn1_srv);
    pthread_join(gn1_th, NULL);
    sh_server_destroy(gn1_srv);

    sh_server_stop(coord_srv);
    pthread_join(coord_th, NULL);
    sh_server_destroy(coord_srv);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);

    test_chunked_rpc_and_key_derivation();
    test_three_node_live_cluster_e2e();

    printf("[test_cluster_proxy] passed=%d failed=%d\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
