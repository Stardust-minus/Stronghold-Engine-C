#ifndef STRONGHOLD_SH_CLUSTER_PROXY_H
#define STRONGHOLD_SH_CLUSTER_PROXY_H

/* =========================================================================
 * sh_cluster_proxy.h — Pure C23 Zero-Dependency Production Multi-Node
 *                      Cluster Proxy Client & Ingress Upstream Router
 *
 * Implements the client/proxy side of Stronghold-Protocol's multi-node
 * cluster architecture (ingress <-> coordinator <-> game-node):
 *   1. Signed Cluster HTTP RPC Client (POST /_cluster/rpc & /_cluster/rpc/prepare)
 *   2. Mutually-Authenticated Binary Link Client (GET /_cluster/link)
 *   3. Game-Node Ticket Bind WS Client (GET /_cluster/game -> cluster.bind)
 *   4. Ingress Upstream Router (health probing, least-loaded game-node
 *      selection, match preparation & admission ticket handoff)
 * ========================================================================= */

#include "stronghold/sh_cluster.h"
#include "stronghold/sh_net.h"
#include "stronghold/sh_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Constants & Status Codes
 * ========================================================================= */

#define SH_CPROXY_MAX_NODES          64u
#define SH_CPROXY_HOST_MAX          128u
#define SH_CPROXY_NODE_ID_MAX       128u
#define SH_CPROXY_ERR_MAX            64u
#define SH_CPROXY_DEFAULT_TIMEOUT_MS 5000
#define SH_CPROXY_WS_MAX_FRAME       SH_LINK_MAX_FRAME

typedef enum ShClusterProxyStatus {
    SH_CPROXY_OK            =  0,
    SH_CPROXY_ERR_ARGS      = -1,
    SH_CPROXY_ERR_CONNECT   = -2,
    SH_CPROXY_ERR_TIMEOUT   = -3,
    SH_CPROXY_ERR_IO        = -4,
    SH_CPROXY_ERR_PROTO     = -5,
    SH_CPROXY_ERR_AUTH      = -6,
    SH_CPROXY_ERR_HTTP      = -7,
    SH_CPROXY_ERR_BUF_SMALL = -8,
    SH_CPROXY_ERR_NO_NODE   = -9,
    SH_CPROXY_ERR_BIND      = -10,
    SH_CPROXY_ERR_CLOSED    = -11,
    SH_CPROXY_ERR_OOM       = -12
} ShClusterProxyStatus;

/* Derives the cluster HMAC key from a cluster_secret string using the exact
 * convention of ShServer (SHA-256 when len < 32 or len > 64, raw bytes otherwise). */
SH_API bool sh_cluster_derive_key(
    const char *secret,
    uint8_t out_key[SH_SHA256_BLOCK_SIZE],
    size_t *out_len);

/* =========================================================================
 * 1. Signed Cluster HTTP RPC Client (POST /_cluster/rpc & /prepare)
 * ========================================================================= */

typedef struct ShClusterRpcResponse {
    int    http_status; /* HTTP status code (e.g. 200, 401, 404, 500) */
    size_t body_len;    /* bytes stored in resp_body_buf (excluding NUL) */
    bool   truncated;   /* true if response body exceeded resp_body_cap - 1 */
} ShClusterRpcResponse;

/* Sends a signed HTTP/1.1 POST request to path (NULL defaults to "/_cluster/rpc")
 * with X-Ark-Cluster-Rpc-Scope/Ts/Nonce/Sig headers, reads either Content-Length
 * or Transfer-Encoding: chunked responses within timeout_ms, and NUL-terminates
 * resp_body_buf (when resp_body_buf != NULL && resp_body_cap > 0). */
SH_API ShClusterProxyStatus sh_cluster_rpc_call(
    const char *host,
    uint16_t port,
    const char *path,
    const ShRpcAuth *auth,
    const char *req_body,
    size_t req_body_len,
    int timeout_ms,
    char *resp_body_buf,
    size_t resp_body_cap,
    ShClusterRpcResponse *out_resp);

/* =========================================================================
 * 2. Mutually-Authenticated Binary Link Client (GET /_cluster/link)
 * ========================================================================= */

typedef struct ShClusterLink {
    int      fd;
    uint8_t *rx_buf;
    size_t   rx_cap;
    size_t   rx_len;
    size_t   rx_pos;
    bool     connected;
    char     peer_proof[65];
} ShClusterLink;

/* Connects to coordinator's GET /_cluster/link WebSocket endpoint using
 * ShLinkAuth (stronghold-link-v1 mutual auth), verifies 101 Switching Protocols,
 * Sec-WebSocket-Accept, and coordinator's X-Ark-Cluster-Link-Proof header. */
SH_API ShClusterProxyStatus sh_cluster_link_connect(
    ShClusterLink *link,
    const char *host,
    uint16_t port,
    const ShLinkAuth *auth,
    int timeout_ms);

/* Sends a pre-encoded sh_net binary mux frame over the WebSocket link. */
SH_API ShClusterProxyStatus sh_cluster_link_send(
    ShClusterLink *link,
    const uint8_t *mux_frame,
    size_t mux_len,
    int timeout_ms);

/* Convenience typed mux frame senders (SH_LINK_OP_OPEN/DATA/FANOUT/CLOSE). */
SH_API ShClusterProxyStatus sh_cluster_link_send_open(
    ShClusterLink *link,
    uint32_t conn_id,
    const char *ip,
    const char *origin,
    const char *proto,
    const char *id,
    int timeout_ms);

SH_API ShClusterProxyStatus sh_cluster_link_send_data(
    ShClusterLink *link,
    uint32_t conn_id,
    const uint8_t *data,
    size_t data_len,
    int timeout_ms);

SH_API ShClusterProxyStatus sh_cluster_link_send_fanout(
    ShClusterLink *link,
    const ShLinkFanoutTarget *targets,
    uint32_t target_count,
    const uint8_t *shared,
    size_t shared_len,
    int timeout_ms);

SH_API ShClusterProxyStatus sh_cluster_link_send_close(
    ShClusterLink *link,
    uint32_t conn_id,
    uint16_t code,
    const uint8_t *reason,
    size_t reason_len,
    int timeout_ms);

/* Receives one binary mux frame into out_buf (up to out_cap bytes).
 * If out_dec != NULL, decodes the frame via sh_link_decode(SH_LINK_FROM_COORDINATOR)
 * with zero-copy pointers referencing out_buf. Auto-replies to WS PING frames. */
SH_API ShClusterProxyStatus sh_cluster_link_recv(
    ShClusterLink *link,
    uint8_t *out_buf,
    size_t out_cap,
    size_t *out_len,
    ShLinkDecoded *out_dec,
    ShLinkFanoutTarget *targets_buf,
    uint32_t max_targets,
    int timeout_ms);

/* Sends an RFC 6455 CLOSE frame (best-effort), closes the socket, and frees buffers. */
SH_API void sh_cluster_link_close(ShClusterLink *link);

/* =========================================================================
 * 3. Game-Node Ticket Bind WS Client (GET /_cluster/game)
 * ========================================================================= */

typedef struct ShClusterGameConn {
    int      fd;
    uint8_t *rx_buf;
    size_t   rx_cap;
    size_t   rx_len;
    size_t   rx_pos;
    bool     connected;
    uint32_t match_id;
    int32_t  seat;
} ShClusterGameConn;

typedef struct ShClusterBindInfo {
    uint32_t match_id;
    int32_t  seat;
    bool     bound;
    bool     started;
    char     err_code[SH_CPROXY_ERR_MAX];
} ShClusterBindInfo;

/* Connects to game-node's GET /_cluster/game WS endpoint, sends
 * {"t":"cluster.bind","ticket":"...","rid":1}, and waits for both
 * cluster.bound and cluster.started while preserving any pipelined
 * live frames (m.public / m.private) in conn's RX buffer for subsequent
 * sh_cluster_game_recv() calls. */
SH_API ShClusterProxyStatus sh_cluster_game_connect_and_bind(
    ShClusterGameConn *conn,
    const char *host,
    uint16_t port,
    const char *ticket,
    int timeout_ms,
    ShClusterBindInfo *out_info);

/* Sends a UTF-8 JSON game frame (masked RFC 6455 TEXT) to the bound game-node. */
SH_API ShClusterProxyStatus sh_cluster_game_send(
    ShClusterGameConn *conn,
    const char *json,
    size_t json_len,
    int timeout_ms);

/* Receives the next UTF-8 JSON game frame (NUL-terminated) from the bound game-node.
 * Auto-replies to WS PING frames and reassembles fragmented TEXT messages. */
SH_API ShClusterProxyStatus sh_cluster_game_recv(
    ShClusterGameConn *conn,
    char *out_json,
    size_t out_cap,
    size_t *out_len,
    int timeout_ms);

/* Sends WS CLOSE (best-effort), closes the socket, and frees internal buffers. */
SH_API void sh_cluster_game_close(ShClusterGameConn *conn);

/* =========================================================================
 * 4. Ingress Upstream Router (ShClusterRouter)
 * ========================================================================= */

typedef enum ShClusterNodeKind {
    SH_CNODE_COORDINATOR = 0,
    SH_CNODE_GAME_NODE   = 1
} ShClusterNodeKind;

typedef struct ShClusterNode {
    ShClusterNodeKind kind;
    char              host[SH_CPROXY_HOST_MAX];
    uint16_t          port;
    char              node_id[SH_CPROXY_NODE_ID_MAX];
    bool              healthy;
    bool              maintenance;
    uint32_t          online;
    uint32_t          rooms;
    uint32_t          active_matches;
    int64_t           last_health_ms;
    uint32_t          consecutive_failures;
    bool              has_telemetry;
    char              load_state[16];
    int64_t           telemetry_at_ms;
    int32_t           window_ms;
    int32_t           sample_age_ms;
    double            cpu_percent;
    double            rss_mib;
    double            heap_mib;
    double            elu_percent;
    double            p95_ms;
    double            p99_ms;
    ShRpcAuth         rpc_auth;
    ShLinkAuth        link_auth;
} ShClusterNode;

typedef struct ShClusterRouter {
    uint8_t       cluster_key[SH_SHA256_BLOCK_SIZE];
    size_t        cluster_key_len;
    int           timeout_ms;
    ShClusterNode nodes[SH_CPROXY_MAX_NODES];
    uint32_t      node_count;
    uint32_t      rr_cursor;
} ShClusterRouter;

typedef struct ShClusterProxyPrepareReq {
    uint32_t    match_id;          /* 0 -> auto-assigned by game-node */
    const char *session_id;        /* optional player/session identifier */
    const char *player_name;       /* optional display name */
    const char *mode;              /* "solo" or "coop" (NULL -> "solo") */
    const char *difficulty;        /* "FUNNY"|"NORMAL"|"HARD"|"ABYSS" (NULL -> "NORMAL") */
    const char *room_code;         /* optional 4-char room code */
    const char *assignment_id;     /* optional assignment identifier */
    const char *preferred_node_id; /* optional target game-node ID; NULL -> least-loaded */
    int32_t     bots;              /* optional bot count */
    int32_t     max_rounds;        /* 0 -> server default */
    int32_t     boss_round;        /* sent when > 0 or has_boss_round == true */
    bool        has_boss_round;    /* set true to explicitly send boss_round == 0 */
    int32_t     result_ms;         /* 0 -> server default */
} ShClusterProxyPrepareReq;

typedef struct ShClusterHandoff {
    char     host[SH_CPROXY_HOST_MAX];
    uint16_t port;
    char     node_id[SH_CPROXY_NODE_ID_MAX];
    uint32_t match_id;
    int32_t  room_idx;
    char     room_code[8];
    char     assignment_id[SH_TICKET_MAX_STR + 1];
    char     ticket[SH_TICKET_MAX_BYTES + 1];
} ShClusterHandoff;

/* Initializes router with shared cluster_secret and default RPC/WS timeout_ms. */
SH_API bool sh_cluster_router_init(
    ShClusterRouter *router,
    const char *cluster_secret,
    int timeout_ms);

/* Releases all per-node auth state and zeros cluster secrets. */
SH_API void sh_cluster_router_destroy(ShClusterRouter *router);

/* Registers an upstream coordinator or game-node. Returns node index >= 0 or -1. */
SH_API int32_t sh_cluster_router_add_node(
    ShClusterRouter *router,
    ShClusterNodeKind kind,
    const char *host,
    uint16_t port,
    const char *node_id);

/* Probes a single registered node via signed POST /_cluster/rpc {"method":"health"}. */
SH_API ShClusterProxyStatus sh_cluster_router_probe_node(
    ShClusterRouter *router,
    uint32_t node_idx);

/* Probes all registered nodes and returns total count of healthy nodes. */
SH_API uint32_t sh_cluster_router_probe_all(ShClusterRouter *router);

/* Selects the least-loaded healthy, non-maintenance game-node (lowest active_matches,
 * tie-breaking by lowest online count, then round-robin). */
SH_API ShClusterProxyStatus sh_cluster_router_select_game_node(
    ShClusterRouter *router,
    uint32_t *out_node_idx);

/* Selects the least-loaded healthy game-node (or preferred_node_id), calls signed
 * POST /_cluster/rpc/prepare, updates load estimate, and returns handoff details. */
SH_API ShClusterProxyStatus sh_cluster_router_prepare_match(
    ShClusterRouter *router,
    const ShClusterProxyPrepareReq *req,
    ShClusterHandoff *out_handoff);

/* Opens a mutually-authenticated binary /_cluster/link to a registered coordinator. */
SH_API ShClusterProxyStatus sh_cluster_router_connect_coordinator_link(
    const ShClusterRouter *router,
    uint32_t coord_idx,
    ShClusterLink *out_link);

/* Read-only node inspection helpers. */
SH_API const ShClusterNode *sh_cluster_router_get_node(
    const ShClusterRouter *router,
    uint32_t node_idx);

SH_API uint32_t sh_cluster_router_healthy_count(
    const ShClusterRouter *router,
    ShClusterNodeKind kind);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_CLUSTER_PROXY_H */
