#ifndef STRONGHOLD_SH_NET_H
#define STRONGHOLD_SH_NET_H

/* =========================================================================
 * sh_net.h — High-Performance Zero-Dependency C23 Network Packet Stack
 *
 * Wire-compatible with Stronghold-Protocol:
 *   A. SIMD WebSocket RFC 6455 codec + strict RFC 3629 UTF-8 validator
 *   B. Zero-copy wsLanes ring-buffer merger & ReplayLog (ShLaneBundle)
 *   C. Zero-GC flat-arena stateTransport / stateDelta engine (ShStateDelta)
 *   D. Cluster link binary codec, zero-alloc frame inspector & rate limiter
 * ========================================================================= */

#include "stronghold/sh_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * A. SIMD WebSocket RFC 6455 Codec & Strict RFC 3629 UTF-8 Validator
 * ========================================================================= */

#define SH_WS_OP_CONT   0x0u
#define SH_WS_OP_TEXT   0x1u
#define SH_WS_OP_BIN    0x2u
#define SH_WS_OP_CLOSE  0x8u
#define SH_WS_OP_PING   0x9u
#define SH_WS_OP_PONG   0xAu

#define SH_WS_RSV1_BIT  0x1u /* bit 0 of ShWsFrame.rsv = RSV1 (compressed) */
#define SH_WS_RSV2_BIT  0x2u
#define SH_WS_RSV3_BIT  0x4u

#define SH_WS_MAX_HEADER_LEN 14u /* 2 + 8 (ext len) + 4 (mask) */

typedef enum ShWsStatus {
    SH_WS_OK            =  0,
    SH_WS_NEED_MORE     =  1,
    SH_WS_ERR_PROTO     = -1,
    SH_WS_ERR_TOO_LARGE = -2
} ShWsStatus;

typedef struct ShWsFrame {
    bool           fin;
    uint8_t        rsv;         /* bit 0 = RSV1, bit 1 = RSV2, bit 2 = RSV3 */
    uint8_t        opcode;      /* SH_WS_OP_* */
    bool           masked;
    uint32_t       mask_key;    /* big-endian wire order: byte0<<24|byte1<<16|byte2<<8|byte3 */
    size_t         header_len;  /* 2..14 */
    uint64_t       payload_len;
    const uint8_t *payload_ptr; /* zero-copy pointer into input buffer */
    size_t         total_len;   /* header_len + payload_len (when SH_WS_OK) */
} ShWsFrame;

/* In-place RFC 6455 XOR masking/unmasking (AVX2 32B/iter + SWAR 8B + scalar).
 * mask_key uses wire byte order: byte 0 = (mask_key>>24)&0xFF .. byte 3 = mask_key&0xFF. */
SH_API void sh_ws_mask_inplace(uint8_t *buf, size_t len, uint32_t mask_key);

/* Scalar reference masking implementation (exact parity with sh_ws_mask_inplace). */
SH_API void sh_ws_mask_inplace_scalar(uint8_t *buf, size_t len, uint32_t mask_key);

/* Zero-copy RFC 6455 frame parser.
 * max_payload == 0 disables payload size limit. */
SH_API ShWsStatus sh_ws_parse_frame(
    const uint8_t *in, size_t in_len, size_t max_payload, ShWsFrame *out);

/* Encodes an unmasked (server->client) RFC 6455 frame header into out (must hold >= 10 bytes).
 * Returns header length (2, 4, or 10). */
SH_API size_t sh_ws_encode_header(
    uint8_t *out, uint8_t opcode, bool fin, bool rsv1, uint64_t payload_len);

/* Single-pass unmasked frame encoder for shared-buffer broadcast fanout.
 * Returns total encoded length, or 0 if out_cap is insufficient. */
SH_API size_t sh_ws_frame_encode(
    uint8_t *out, size_t out_cap, uint8_t opcode, bool fin, bool rsv1,
    const uint8_t *payload, size_t payload_len);

/* Single-pass masked frame encoder (e.g. client->server).
 * Returns total encoded length, or 0 if out_cap is insufficient. */
SH_API size_t sh_ws_frame_encode_masked(
    uint8_t *out, size_t out_cap, uint8_t opcode, bool fin, bool rsv1,
    uint32_t mask_key, const uint8_t *payload, size_t payload_len);

/* Strict RFC 3629 UTF-8 validator with AVX2/SWAR ASCII fast-path.
 * Rejects overlong sequences, UTF-16 surrogates (U+D800..U+DFFF), >U+10FFFF, and truncations. */
SH_API bool sh_utf8_valid(const uint8_t *buf, size_t len);

/* Scalar reference UTF-8 validator (exact parity with sh_utf8_valid). */
SH_API bool sh_utf8_valid_scalar(const uint8_t *buf, size_t len);

/* =========================================================================
 * B. Zero-Copy wsLanes Ring-Buffer Merger & ReplayLog (ShLaneBundle)
 * ========================================================================= */

#define SH_MAX_LANES              3u
#define SH_LANE_MAX_SEQ_DIGITS   15u
#define SH_LANE_REPLAY_MS     10000u
#define SH_LANE_REPLAY_BYTES (128u * 1024u)
#define SH_LANE_MAX_PENDING    1024u
#define SH_LANE_MAX_PENDING_BYTES (8u * 1024u * 1024u)
#define SH_LANE_CLOSE_REFUSED  4003u
#define SH_LANE_CLOSE_GAP      4004u

typedef enum ShLaneStatus {
    SH_LANE_OK            =  0,
    SH_LANE_ERR_ARGS      = -1,
    SH_LANE_ERR_FRAME     = -2, /* malformed <seq>|<payload> */
    SH_LANE_ERR_ORDER     = -3, /* non-increasing seq on a single lane */
    SH_LANE_ERR_BACKLOG   = -4, /* pending > 1024 frames or > 8 MiB */
    SH_LANE_ERR_GAP       = -5, /* all open lanes passed merged_seq+1 while pending > 0 */
    SH_LANE_ERR_BUF_SMALL = -6, /* output buffer too small */
    SH_LANE_ERR_FULL      = -7, /* all SH_MAX_LANES slots occupied */
    SH_LANE_ERR_OOM       = -8
} ShLaneStatus;

typedef struct ShReplayEntry {
    uint64_t seq;
    uint64_t at_ms;
    uint32_t offset; /* offset inside contiguous byte ring */
    uint32_t length;
    uint32_t flags;  /* caller metadata (e.g. compression flag) */
} ShReplayEntry;

typedef struct ShReplayRing {
    uint8_t       *data;       /* circular byte arena (frames kept contiguous) */
    uint32_t       data_cap;
    uint32_t       data_head;
    uint32_t       data_tail;
    uint32_t       data_wrap;  /* valid end watermark when wrapped */
    uint32_t       payload_bytes; /* sum of active entry lengths */
    uint32_t       max_bytes;  /* default SH_LANE_REPLAY_BYTES (128 KiB) */
    uint32_t       ttl_ms;     /* default SH_LANE_REPLAY_MS (10,000 ms) */
    ShReplayEntry *entries;    /* circular entry index */
    uint32_t       ent_cap;    /* power of 2 */
    uint32_t       ent_head;
    uint32_t       ent_count;
} ShReplayRing;

typedef struct ShLanePendingSlot {
    uint64_t seq;
    uint8_t *data;
    uint32_t len;
    uint8_t  state; /* 0 = empty, 1 = occupied, 2 = tombstone */
} ShLanePendingSlot;

typedef struct ShLaneSlot {
    bool     active;
    bool     waiting_pong;
    uint64_t last_rx_seq;
    uint64_t last_activity_ms;
    uint64_t buffered_bytes;
    uint32_t sync_epoch; /* lanes with equal sync_epoch share pre-framed TX buffer */
} ShLaneSlot;

typedef struct ShLaneBundle {
    ShLaneSlot         lanes[SH_MAX_LANES];
    uint32_t           active_lanes;
    uint32_t           tx_sync_epoch;
    uint64_t           out_seq;
    uint64_t           merged_seq;
    ShReplayRing       replay;
    ShLanePendingSlot *pending_tab;
    uint32_t           pending_cap;     /* power of 2 (0 when lazy/unallocated) */
    uint32_t           pending_count;
    uint32_t           pending_tombstones;
    size_t             pending_bytes;
    uint32_t           max_pending;
    size_t             max_pending_bytes;
} ShLaneBundle;

typedef void (*ShLaneReplayFn)(
    uint64_t seq, const uint8_t *frame, size_t frame_len, uint32_t flags, void *ctx);

typedef void (*ShLaneDeliverFn)(
    uint64_t seq, const uint8_t *payload, size_t payload_len, void *ctx);

/* Zero-copy ASCII `<seq>|<payload>` splitter matching shared/lanes.js splitLaneBytes. */
SH_API bool sh_lane_split(
    const uint8_t *in, size_t len,
    uint64_t *out_seq, const uint8_t **out_payload, size_t *out_payload_len);

/* Formats `0|{"ack":<ack_seq>}` control frame into out. Returns length or 0 if too small. */
SH_API size_t sh_lane_format_ack(uint8_t *out, size_t out_cap, uint64_t ack_seq);

/* Initializes/destroys a ShLaneBundle (lazy allocations: ~256B base footprint when idle). */
SH_API void sh_lane_bundle_init(ShLaneBundle *bundle);
SH_API void sh_lane_bundle_destroy(ShLaneBundle *bundle);

/* Adds a lane at slot_idx (0..SH_MAX_LANES-1) or first free slot if slot_idx < 0.
 * Returns assigned lane index [0..SH_MAX_LANES-1], or negative ShLaneStatus on error. */
SH_API int sh_lane_add(ShLaneBundle *bundle, int slot_idx, uint64_t now_ms);

/* Removes a lane. Returns SH_LANE_ERR_GAP if pending frames can no longer be filled. */
SH_API ShLaneStatus sh_lane_remove(ShLaneBundle *bundle, int lane_idx);

/* Marks all active lanes as sharing the current tx_sync_epoch (post-replay catch-up). */
SH_API void sh_lane_sync_all(ShLaneBundle *bundle);

/* Returns true if all active lanes share tx_sync_epoch (can share identical pre-framed/compressed buf). */
SH_API bool sh_lane_all_synced(const ShLaneBundle *bundle);

/* Single-pass TX framing: increments out_seq, writes `<out_seq>|<payload>` into out_frame_buf
 * (optionally prefixed with RFC 6455 TEXT header when wrap_ws_frame == true), and records the
 * lane frame in O(1) ShReplayRing. */
SH_API ShLaneStatus sh_lane_tx_prepare(
    ShLaneBundle *bundle,
    const uint8_t *payload, size_t payload_len,
    uint64_t now_ms,
    bool wrap_ws_frame, bool ws_rsv1, uint32_t replay_flags,
    uint8_t *out_frame_buf, size_t out_cap,
    size_t *out_len);

/* Replays unacknowledged frames (seq > ack_seq) oldest-first in O(replayed).
 * Returns number of replayed frames. */
SH_API uint32_t sh_lane_replay_after(
    ShLaneBundle *bundle, uint64_t ack_seq, uint64_t now_ms,
    ShLaneReplayFn cb, void *ctx);

/* Processes one received lane frame on lane_idx:
 * handles seq==0 control frames, drops duplicates, delivers in-order + consecutive buffered
 * frames via deliver_cb, enforces 1024-frame / 8 MiB backlog limit and gap detection. */
SH_API ShLaneStatus sh_lane_rx(
    ShLaneBundle *bundle, int lane_idx,
    const uint8_t *raw, size_t raw_len, uint64_t now_ms,
    ShLaneDeliverFn deliver_cb, void *deliver_ctx);

/* =========================================================================
 * C. Exact stateTransport / stateDelta Zero-GC C Arena Engine (ShStateDelta)
 * ========================================================================= */

#define SH_STATE_DELTA_VERSION   1u
#define SH_DELTA_MAX_OPS      4096u
#define SH_DELTA_MAX_DEPTH      64u
#define SH_DELTA_FULL_OVERHEAD  64u

typedef enum ShStateKind {
    SH_STATE_KIND_PUBLIC  = 0, /* "m.public" */
    SH_STATE_KIND_PRIVATE = 1, /* "m.private" */
    SH_STATE_KIND_COUNT   = 2
} ShStateKind;

typedef enum ShDeltaStatus {
    SH_DELTA_OK            =  0,
    SH_DELTA_FALLBACK_FULL =  1, /* >4096 ops, >64 depth, unsafe key, or patch >= full+64 */
    SH_DELTA_ERR_ARGS      = -1,
    SH_DELTA_ERR_JSON      = -2,
    SH_DELTA_ERR_BUF_SMALL = -3,
    SH_DELTA_ERR_OOM       = -4,
    SH_DELTA_ERR_NOT_FOUND = -5
} ShDeltaStatus;

typedef struct ShDeltaStats {
    uint64_t full_frames;
    uint64_t delta_frames;
    uint64_t full_bytes;
    uint64_t delta_bytes;
    uint64_t plain_bytes_avoided;
    uint64_t cache_hits;
    uint64_t cache_misses;
    uint64_t active_snaps;
} ShDeltaStats;

typedef struct ShDeltaGroup {
    const uint8_t *wire_ptr;
    size_t         wire_len;
    bool           is_delta;
    bool           is_plain;     /* socket disabled or terminal m.public */
    uint64_t       prev_snap_id;
    uint32_t      *socket_ids;   /* slice into caller-supplied scratch buffer */
    uint32_t       socket_count;
} ShDeltaGroup;

typedef struct ShStateDelta ShStateDelta;

/* Single-pass zero-alloc 64-bit hash of a UTF-8 JSON object that skips top-level
 * `"serverNow":<value>` regardless of key position (eliminates double JSON.stringify). */
SH_API uint64_t sh_json_hash_ignore_server_now(const uint8_t *json, size_t len);

/* Standalone exact diffState(before, after) emitting raw JSON patch array `[...]`.
 * Returns SH_DELTA_OK with *out_len set, SH_DELTA_FALLBACK_FULL if full frame required,
 * or negative ShDeltaStatus on invalid JSON / buffer overflow. */
SH_API ShDeltaStatus sh_delta_diff_json(
    const uint8_t *before_json, size_t before_len,
    const uint8_t *after_json, size_t after_len,
    uint8_t *out_patch, size_t out_cap, size_t *out_len);

/* Create/destroy stateDelta engine. */
SH_API ShStateDelta *sh_delta_create(uint32_t initial_socket_cap);
SH_API void sh_delta_destroy(ShStateDelta *eng);

/* Per-socket negotiation & lifecycle (stateDelta v1). */
SH_API ShDeltaStatus sh_delta_socket_enable(ShStateDelta *eng, uint32_t socket_id, bool enabled);
SH_API bool sh_delta_socket_enabled(const ShStateDelta *eng, uint32_t socket_id);
SH_API void sh_delta_socket_reset(ShStateDelta *eng, uint32_t socket_id);
SH_API void sh_delta_socket_remove(ShStateDelta *eng, uint32_t socket_id);

/* Interns an encoded UTF-8 snapshot into a refcounted flat C arena (zero V8 objects).
 * Returns monotonic snap_id (>= 1) with caller refcount=1, or 0 on parse/type error. */
SH_API uint64_t sh_delta_intern_snap(
    ShStateDelta *eng, ShStateKind kind, const uint8_t *utf8, size_t len);

/* Releases caller's reference to snap_id; frees arena & cached transitions when refcount == 0. */
SH_API void sh_delta_release_snap(ShStateDelta *eng, uint64_t snap_id);

/* Returns true if an interned m.public snapshot has terminal phase ("RESULT" or "ENDED"). */
SH_API bool sh_delta_snap_is_terminal(const ShStateDelta *eng, uint64_t snap_id);

/* Batch fanout preparation: groups sockets sharing the same prev_snap_id so each unique
 * baseline delta is computed and serialized ONCE, cached in the engine, and returned as
 * compact { wire_ptr, wire_len, socket_ids[] } groups ready for OP.FANOUT / single-buffer TX.
 * scratch_sock_buf must have capacity >= socket_count. */
SH_API ShDeltaStatus sh_delta_prepare_batch(
    ShStateDelta *eng,
    ShStateKind kind,
    uint64_t snap_id,
    const uint32_t *socket_ids,
    uint32_t socket_count,
    ShDeltaGroup *out_groups,
    uint32_t max_groups,
    uint32_t *out_group_count,
    uint32_t *scratch_sock_buf);

/* Advances socket's committed baseline to snap_id (updating refcounts & stats). */
SH_API ShDeltaStatus sh_delta_commit(
    ShStateDelta *eng, uint32_t socket_id, ShStateKind kind, uint64_t snap_id);

/* Commits all sockets in a prepared ShDeltaGroup (no-op for plain/terminal groups). */
SH_API ShDeltaStatus sh_delta_commit_group(
    ShStateDelta *eng, ShStateKind kind, uint64_t snap_id, const ShDeltaGroup *group);

/* Reads engine counters. */
SH_API void sh_delta_get_stats(const ShStateDelta *eng, ShDeltaStats *out_stats);

/* =========================================================================
 * D. Cluster Link Binary Codec, Zero-Alloc Frame Inspector & Rate Limiter
 * ========================================================================= */

#define SH_LINK_OP_OPEN            1u
#define SH_LINK_OP_DATA            2u
#define SH_LINK_OP_CLOSE           3u
#define SH_LINK_OP_FANOUT          4u

#define SH_LINK_HEADER_LEN         5u
#define SH_LINK_MAX_CONN_ID        0x7FFFFFFFu
#define SH_LINK_MAX_FRAME          (16u * 1024u * 1024u)
#define SH_LINK_MAX_CLIENT_TEXT    (64u * 1024u)
#define SH_LINK_MAX_FANOUT_TARGETS 4096u
#define SH_LINK_MAX_CLOSE_REASON   123u
#define SH_LINK_ABNORMAL_CODE      1006u

typedef enum ShLinkSender {
    SH_LINK_FROM_INGRESS     = 0,
    SH_LINK_FROM_COORDINATOR = 1
} ShLinkSender;

typedef enum ShLinkStatus {
    SH_LINK_OK             =  0,
    SH_LINK_ERR_BAD_FRAME  = -1,
    SH_LINK_ERR_BAD_CONN   = -2,
    SH_LINK_ERR_BAD_OPEN   = -3,
    SH_LINK_ERR_BAD_DATA   = -4,
    SH_LINK_ERR_BAD_CLOSE  = -5,
    SH_LINK_ERR_BAD_FANOUT = -6,
    SH_LINK_ERR_BAD_UTF8   = -7,
    SH_LINK_ERR_UNKNOWN_OP = -8,
    SH_LINK_ERR_BUF_SMALL  = -9
} ShLinkStatus;

typedef struct ShLinkFanoutTarget {
    uint32_t       conn_id;
    const uint8_t *prefix_ptr;
    uint32_t       prefix_len;
    const uint8_t *suffix_ptr;
    uint32_t       suffix_len;
} ShLinkFanoutTarget;

typedef struct ShLinkDecoded {
    uint8_t        op;
    uint32_t       conn_id;      /* OPEN, DATA, CLOSE */
    const uint8_t *data_ptr;     /* OPEN json, DATA utf8, CLOSE reason, FANOUT shared */
    size_t         data_len;
    uint16_t       close_code;   /* CLOSE */
    uint32_t       target_count; /* FANOUT */
    /* Extracted OPEN fields (zero-copy raw slices when op == SH_LINK_OP_OPEN) */
    const uint8_t *open_ip_ptr;
    size_t         open_ip_len;
    const uint8_t *open_origin_ptr;
    size_t         open_origin_len;
    const uint8_t *open_proto_ptr;
    size_t         open_proto_len;
    const uint8_t *open_id_ptr;
    size_t         open_id_len;
    bool           open_has_id;
} ShLinkDecoded;

/* Zero-alloc single-pass cluster link encoders (return bytes written, or 0 on error). */
SH_API size_t sh_link_encode_open(
    uint8_t *out, size_t out_cap, uint32_t conn_id,
    const char *ip, const char *origin, const char *proto, const char *id);

SH_API size_t sh_link_encode_data(
    uint8_t *out, size_t out_cap, uint32_t conn_id,
    const uint8_t *data, size_t data_len);

SH_API size_t sh_link_encode_close(
    uint8_t *out, size_t out_cap, uint32_t conn_id,
    uint16_t code, const uint8_t *reason, size_t reason_len);

SH_API size_t sh_link_encode_fanout(
    uint8_t *out, size_t out_cap,
    const ShLinkFanoutTarget *targets, uint32_t target_count,
    const uint8_t *shared, size_t shared_len);

/* Strict zero-copy decoder matching server/cluster/link.js decodeFrame().
 * For OP_FANOUT, caller supplies targets_buf[max_targets] to receive zero-copy target views. */
SH_API ShLinkStatus sh_link_decode(
    const uint8_t *in, size_t in_len, ShLinkSender from,
    ShLinkDecoded *out,
    ShLinkFanoutTarget *targets_buf, uint32_t max_targets);

/* -------------------------------------------------------------------------
 * Single-Pass Zero-Alloc C2S/S2C JSON Frame Inspector
 * ------------------------------------------------------------------------- */

typedef struct ShFrameInspect {
    bool           valid_utf8;
    bool           valid_object;
    bool           has_type;
    const uint8_t *type_ptr;
    size_t         type_len;
    bool           has_rid;
    bool           rid_is_int;
    int64_t        rid_int;
    const uint8_t *rid_raw_ptr;
    size_t         rid_raw_len;
    bool           has_phase;
    const uint8_t *phase_ptr;
    size_t         phase_len;
    bool           is_compressible;     /* exact wsCompression.js COMPRESSIBLE allowlist */
    bool           is_heavy;            /* exact net.js HEAVY_TYPES allowlist */
    bool           is_state_kind;       /* m.public or m.private */
    bool           is_terminal_public;  /* m.public && phase in {RESULT, ENDED} */
} ShFrameInspect;

SH_API void sh_net_inspect_frame(const uint8_t *buf, size_t len, ShFrameInspect *out);
SH_API bool sh_net_is_compressible_type(const uint8_t *type, size_t len);
SH_API bool sh_net_is_heavy_type(const uint8_t *type, size_t len);

/* -------------------------------------------------------------------------
 * Compact Dual Token Bucket Rate Limiter (exactly 32 bytes per connection)
 * General: 40/s burst 40, >400 drops/s triggers close (1008)
 * Heavy:   2/s burst 6
 * ------------------------------------------------------------------------- */

#define SH_NET_RATE_PER_SEC       40u
#define SH_NET_RATE_BURST         40u
#define SH_NET_ABUSE_DROPS_PER_SEC 400u
#define SH_NET_HEAVY_PER_SEC       2u
#define SH_NET_HEAVY_BURST         6u

#define SH_RL_FLAG_ABUSE_CLOSED   0x0001u

typedef enum ShRateLimitResult {
    SH_RL_ALLOW        = 0,
    SH_RL_DENY_GENERAL = 1,
    SH_RL_DENY_HEAVY   = 2,
    SH_RL_CLOSE_ABUSE  = 3  /* >400 general drops within 1000 ms window */
} ShRateLimitResult;

typedef struct ShRateLimitConfig {
    uint16_t rate_per_sec;
    uint16_t rate_burst;
    uint16_t abuse_drops_per_sec;
    uint16_t heavy_per_sec;
    uint16_t heavy_burst;
} ShRateLimitConfig;

typedef struct ShConnRateLimit {
    uint64_t gen_last_ms;        /*  8 B */
    uint64_t heavy_last_ms;      /*  8 B */
    uint64_t drop_window_ms;     /*  8 B */
    uint16_t gen_tokens_milli;   /*  2 B (tokens * 1000, max 65,535) */
    uint16_t heavy_tokens_milli; /*  2 B (tokens * 1000, max 65,535) */
    uint16_t drops;              /*  2 B */
    uint16_t flags;              /*  2 B */
} ShConnRateLimit;               /* 32 B total */

_Static_assert(sizeof(ShConnRateLimit) == 32, "ShConnRateLimit must be exactly 32 bytes");

SH_API void sh_ratelimit_init(
    ShConnRateLimit *rl, uint64_t now_ms, const ShRateLimitConfig *cfg);

/* Consumes 1 general token (and 1 heavy token if is_heavy == true).
 * Pass cfg == NULL to use Stronghold-Protocol defaults (40/40/400, 2/6). */
SH_API ShRateLimitResult sh_ratelimit_take(
    ShConnRateLimit *rl, uint64_t now_ms, bool is_heavy, const ShRateLimitConfig *cfg);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_NET_H */
