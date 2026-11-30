#ifndef STRONGHOLD_SH_CLUSTER_H
#define STRONGHOLD_SH_CLUSTER_H

/* =========================================================================
 * sh_cluster.h — Pure C23 Zero-Dependency Production Cluster Crypto,
 *                Admission Tickets, RPC/Link Auth, OnlineLimit Hot-Reload,
 *                Signed Identity Cookies & Match Receipts + 24 KiB Chunker
 *
 * 100% wire-compatible with Stronghold-Protocol cluster/auth formats.
 * Zero external dependencies (no OpenSSL, no libc crypto).
 * ========================================================================= */

#include "stronghold/sh_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Constants
 * ========================================================================= */

#define SH_SHA256_DIGEST_SIZE          32u
#define SH_SHA256_BLOCK_SIZE           64u
#define SH_SHA256_HEX_SIZE             64u

#define SH_MAX_SAFE_INT                INT64_C(9007199254740991)

/* Admission tickets */
#define SH_TICKET_MAX_BYTES            4096u
#define SH_TICKET_MAX_STR              128u
#define SH_TICKET_SIG_LEN              43u
#define SH_TICKET_JTI_LEN              22u
#define SH_TICKET_DEFAULT_TTL_MS       30000
#define SH_TICKET_MAX_FUTURE_SKEW_MS   2000
#define SH_TICKET_DEFAULT_ISSUER       "stronghold-cluster"

/* Private HTTP RPC auth (stronghold-rpc-v1) */
#define SH_RPC_PATH                    "/_cluster/rpc"
#define SH_RPC_PREPARE_PATH            "/_cluster/rpc/prepare"
#define SH_RPC_MAX_BYTES               (64u * 1024u)
#define SH_RPC_PREPARE_MAX_BYTES       (2u * 1024u * 1024u)
#define SH_RPC_DEFAULT_MAX_AGE_MS      10000
#define SH_RPC_MAX_AGE_MS              30000
#define SH_RPC_DEFAULT_MAX_FUTURE_MS   1000
#define SH_RPC_MAX_FUTURE_MS           2000
#define SH_NONCE_DEFAULT_CAPACITY      4096u

/* Multiplexed ingress link auth (stronghold-link-v1) */
#define SH_LINK_PATH                   "/_cluster/link"
#define SH_LINK_SCOPE_MAX              64u

/* OnlineLimit hot-reload watcher */
#define SH_ONLINE_LIMIT_MAX            1000000
#define SH_ONLINE_LIMIT_DEFAULT_POLL_MS 5000
#define SH_ONLINE_LIMIT_MIN_POLL_MS    250
#define SH_SERVER_FULL_RETRY_MS        20000
#define SH_ONLINE_LIMIT_PATH_MAX       512u

/* Identity cookies (id1.*) & Match receipts (rc1.*) */
#define SH_KEYRING_MAX_KEYS            2u
#define SH_KEY_LABEL_MAX               16u
#define SH_IDENTITY_MAX_LEN            256u
#define SH_RECEIPT_MAX_LEN             256u
#define SH_RECEIPT_FUTURE_SKEW_MS      60000
#define SH_RECEIPT_MAX_ROUNDS          99u
#define SH_RECEIPT_MAX_TROPHIES        99u

/* 24 KiB cluster receipt chunker (end.chunk / end.commit) */
#define SH_RECEIPT_CHUNK_BYTES         (24u * 1024u)
#define SH_RECEIPT_CHUNK_B64_MAX       32768u
#define SH_RECEIPT_MAX_PAYLOAD_BYTES   (2u * 1024u * 1024u)
#define SH_RECEIPT_MAX_BUFFERED_BYTES  (64u * 1024u * 1024u)
#define SH_RECEIPT_DEFAULT_TTL_MS      15000
#define SH_RECEIPT_MAX_TTL_MS          60000
#define SH_RECEIPT_MAX_RECORDS         1024u
#define SH_RECEIPT_MAX_PARTS           86u

/* =========================================================================
 * A. Pure-C23 Crypto Primitives (src/core/crypto_sha256.c)
 * ========================================================================= */

typedef struct ShSha256Ctx {
    uint32_t state[8];
    uint64_t total_len;
    uint8_t  buf[64];
    size_t   buf_len;
} ShSha256Ctx;

/* Streaming FIPS 180-4 SHA-256. */
SH_API void sh_sha256_init(ShSha256Ctx *ctx);
SH_API void sh_sha256_update(ShSha256Ctx *ctx, const uint8_t *data, size_t len);
SH_API void sh_sha256_final(ShSha256Ctx *ctx, uint8_t out[SH_SHA256_DIGEST_SIZE]);

/* One-shot FIPS 180-4 SHA-256. */
SH_API void sh_sha256(const uint8_t *data, size_t len, uint8_t out[SH_SHA256_DIGEST_SIZE]);

/* Lowercase hex encoder (writes NUL terminator).
 * Returns encoded length (in_len * 2), or 0 if out_cap < in_len * 2 + 1. */
SH_API size_t sh_hex_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap);

/* Strict lowercase hex decoder (accepts [0-9a-f] only, even length). */
SH_API bool sh_hex_decode_lower(
    const char *hex, size_t hex_len, uint8_t *out, size_t out_cap, size_t *out_len);

/* RFC 2104 HMAC-SHA256. */
SH_API void sh_hmac_sha256(
    const uint8_t *key, size_t key_len,
    const uint8_t *msg, size_t msg_len,
    uint8_t out[SH_SHA256_DIGEST_SIZE]);

/* Constant-time byte comparison. */
SH_API bool sh_ct_equal(const uint8_t *a, const uint8_t *b, size_t len);

/* Exact unpadded RFC 4648 base64url encoded length (excluding NUL). */
SH_API size_t sh_b64url_encoded_len(size_t in_len);

/* RFC 4648 unpadded base64url encoder (writes NUL terminator).
 * Returns encoded length, or 0 if buffer is too small (for in_len > 0). */
SH_API size_t sh_b64url_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap);

/* Strict canonical RFC 4648 unpadded base64url decoder.
 * Rejects padding '=', non-alphabet bytes, length % 4 == 1, and non-zero trailing bits. */
SH_API bool sh_b64url_decode(
    const char *in, size_t in_len, uint8_t *out, size_t out_cap, size_t *out_len);

/* Cryptographically secure random bytes (Linux getrandom() with /dev/urandom fallback). */
SH_API bool sh_random_bytes(uint8_t *out, size_t len);

/* =========================================================================
 * B1. Admission Tickets (exact wire match to server/cluster/tickets.js)
 * ========================================================================= */

typedef struct ShTicketClaims {
    char    session_id[SH_TICKET_MAX_STR + 1];
    char    room_code[SH_TICKET_MAX_STR + 1];
    char    assignment_id[SH_TICKET_MAX_STR + 1];
    char    node_id[SH_TICKET_MAX_STR + 1];
    char    role[16]; /* "player" or "spectator" */
    char    build[SH_TICKET_MAX_STR + 1];
    int64_t protocol; /* positive safe integer, e.g. 1 */
} ShTicketClaims;

typedef struct ShTicketPayload {
    int64_t        v;
    char           iss[SH_TICKET_MAX_STR + 1];
    int64_t        iat;
    int64_t        exp;
    char           jti[SH_TICKET_JTI_LEN + 1];
    ShTicketClaims claims;
} ShTicketPayload;

typedef struct ShTicketAuthority {
    uint8_t key[SH_SHA256_BLOCK_SIZE];
    size_t  key_len;
    char    issuer[SH_TICKET_MAX_STR + 1];
    int64_t ttl_ms;
    int64_t future_skew_ms;
} ShTicketAuthority;

/* Initializes a ticket signing/verification authority.
 * key_len must be >= 32. issuer NULL defaults to "stronghold-cluster".
 * ttl_ms must be > 0. future_skew_ms must be in [0, 2000]. */
SH_API bool sh_ticket_authority_init(
    ShTicketAuthority *auth,
    const uint8_t *key, size_t key_len,
    const char *issuer,
    int64_t ttl_ms,
    int64_t future_skew_ms);

/* Signs an admission ticket. opt_jti may be NULL (generates 16 random bytes -> 22-char b64url)
 * or a caller-provided canonical 22-char b64url jti (useful for deterministic interop tests).
 * Returns token length (excluding NUL), or 0 on error. */
SH_API size_t sh_ticket_sign(
    const ShTicketAuthority *auth,
    const ShTicketClaims *claims,
    int64_t now_ms,
    const char *opt_jti,
    char *out_token, size_t out_cap);

/* Verifies an admission ticket: canonical base64url, constant-time HMAC-SHA256,
 * exact canonical JSON re-serialization equality, clock skew/expiry, and live claim match. */
SH_API bool sh_ticket_verify(
    const ShTicketAuthority *auth,
    const char *token, size_t token_len,
    const ShTicketClaims *expected,
    int64_t now_ms,
    ShTicketPayload *out_payload);

/* =========================================================================
 * B2. Bounded Single-Use Replay Nonce Cache
 * ========================================================================= */

typedef struct ShNonceEntry {
    uint8_t nonce[16];
    int64_t expires_at_ms;
    uint8_t state; /* 0 = empty, 1 = occupied, 2 = tombstone */
} ShNonceEntry;

typedef struct ShNonceCache {
    ShNonceEntry *entries;
    size_t        capacity; /* power of 2 */
    size_t        count;
    size_t        tombstones;
    int64_t       max_age_ms;
    int64_t       max_future_ms;
} ShNonceCache;

/* Initializes a bounded replay cache. capacity == 0 uses SH_NONCE_DEFAULT_CAPACITY. */
SH_API bool sh_nonce_cache_init(
    ShNonceCache *cache, size_t capacity, int64_t max_age_ms, int64_t max_future_ms);

SH_API void sh_nonce_cache_destroy(ShNonceCache *cache);

/* Sweeps all entries with expires_at_ms <= now_ms. Returns active count remaining. */
SH_API size_t sh_nonce_cache_sweep(ShNonceCache *cache, int64_t now_ms);

/* Sweeps expired entries, checks if nonce16 was seen, and inserts with expires_at_ms.
 * Returns true if fresh and inserted; false on replay or table full (fail-closed). */
SH_API bool sh_nonce_cache_check_and_insert(
    ShNonceCache *cache, const uint8_t nonce16[16], int64_t now_ms, int64_t expires_at_ms);

/* =========================================================================
 * B3. Private HTTP RPC Auth (exact match to server/cluster/rpc.js)
 * ========================================================================= */

typedef struct ShRpcHeaders {
    char scope[SH_TICKET_MAX_STR + 1];
    char time_str[24];
    char nonce[33];
    char signature[65];
} ShRpcHeaders;

typedef struct ShRpcAuth {
    uint8_t      key[SH_SHA256_BLOCK_SIZE];
    size_t       key_len;
    char         scope[SH_TICKET_MAX_STR + 1];
    int64_t      max_age_ms;
    int64_t      max_future_ms;
    ShNonceCache nonces;
} ShRpcAuth;

SH_API bool sh_rpc_auth_init(
    ShRpcAuth *auth,
    const uint8_t *key, size_t key_len,
    const char *scope,
    int64_t max_age_ms,
    int64_t max_future_ms,
    size_t nonce_cap);

SH_API void sh_rpc_auth_destroy(ShRpcAuth *auth);

/* Signs an RPC request for path (NULL defaults to "/_cluster/rpc").
 * opt_nonce_hex may be NULL to generate 16 random bytes -> 32 lowercase hex chars. */
SH_API bool sh_rpc_sign(
    const ShRpcAuth *auth,
    const char *path,
    const uint8_t *body, size_t body_len,
    int64_t now_ms,
    const char *opt_nonce_hex,
    ShRpcHeaders *out_headers);

/* Verifies an RPC request and consumes its single-use nonce on success. */
SH_API bool sh_rpc_verify(
    ShRpcAuth *auth,
    const char *path,
    const ShRpcHeaders *headers,
    const uint8_t *body, size_t body_len,
    int64_t now_ms);

/* =========================================================================
 * B4. Multiplexed Ingress Link Mutual Auth (exact match to cluster/link.js)
 * ========================================================================= */

typedef struct ShLinkAuth {
    uint8_t      key[SH_SHA256_BLOCK_SIZE];
    size_t       key_len;
    char         scope[SH_LINK_SCOPE_MAX + 1];
    int64_t      max_age_ms;
    int64_t      max_future_ms;
    ShNonceCache nonces;
} ShLinkAuth;

SH_API bool sh_link_auth_init(
    ShLinkAuth *auth,
    const uint8_t *key, size_t key_len,
    const char *scope,
    int64_t max_age_ms,
    int64_t max_future_ms,
    size_t nonce_cap);

SH_API void sh_link_auth_destroy(ShLinkAuth *auth);

/* Signs a GET /_cluster/link upgrade request. */
SH_API bool sh_link_sign(
    const ShLinkAuth *auth,
    int64_t now_ms,
    const char *opt_nonce_hex,
    ShRpcHeaders *out_headers);

/* Verifies upgrade request headers and consumes single-use nonce.
 * If out_nonce != NULL, copies the accepted 32-char lowercase hex nonce + NUL. */
SH_API bool sh_link_verify(
    ShLinkAuth *auth,
    const ShRpcHeaders *headers,
    int64_t now_ms,
    char out_nonce[33]);

/* Computes Coordinator 101 X-Ark-Cluster-Link-Proof (64 lowercase hex + NUL). */
SH_API bool sh_link_proof(
    const ShLinkAuth *auth, const char *nonce, char out_proof[65]);

/* Verifies Coordinator 101 X-Ark-Cluster-Link-Proof in constant time. */
SH_API bool sh_link_verify_proof(
    const ShLinkAuth *auth, const char *nonce, const char *proof);

/* =========================================================================
 * B5. OnlineLimit Hot-Reload File Watcher (exact match to onlineLimit.js)
 * ========================================================================= */

typedef struct ShOnlineLimitValues {
    int32_t limit;
    int32_t max_rooms;
    int32_t max_rooms_per_addr;
    int32_t max_matches_per_addr;
    int32_t max_bots;
    int32_t max_bots_per_addr;
    uint8_t has_max_rooms;
    uint8_t has_max_rooms_per_addr;
    uint8_t has_max_matches_per_addr;
    uint8_t has_max_bots;
    uint8_t has_max_bots_per_addr;
    bool    maintenance;
} ShOnlineLimitValues;

typedef void (*ShMaintenanceChangeFn)(bool maintenance, void *user_data);

typedef struct ShOnlineLimit {
    char                  path[SH_ONLINE_LIMIT_PATH_MAX];
    int64_t               poll_ms;
    int64_t               last_poll_ms;
    bool                  has_stamp;
    bool                  is_missing;
    int64_t               stamp_mtime_sec;
    int64_t               stamp_mtime_nsec;
    int64_t               stamp_size;
    uint64_t              stamp_ino;
    ShOnlineLimitValues   values;
    ShMaintenanceChangeFn on_maintenance;
    void                 *user_data;
    uint64_t              reload_count;
    uint64_t              error_count;
} ShOnlineLimit;

/* Strict flat JSON parser for onlineLimit files.
 * Accepts ONLY optional integer keys limit/maxRooms/maxRoomsPerAddr/
 * maxMatchesPerAddr/maxBots/maxBotsPerAddr (0..1000000) and maintenance (0 or 1 integer ONLY).
 * Rejects booleans, floats, unknown keys, duplicate keys, arrays, or trailing data. */
SH_API bool sh_online_limit_parse(
    const char *json, size_t json_len, ShOnlineLimitValues *out_values);

/* Initializes watcher for file path. poll_ms <= 0 defaults to 5000 ms (min 250 ms). */
SH_API bool sh_online_limit_init(
    ShOnlineLimit *ol,
    const char *path,
    int64_t poll_ms,
    ShMaintenanceChangeFn on_maintenance,
    void *user_data);

/* Polls stat(path) if force==true or (now_ms - last_poll_ms >= poll_ms).
 * Returns true if values changed (valid reload or ENOENT reset), false otherwise.
 * Invalid/malformed files fail closed and preserve ALL previous values. */
SH_API bool sh_online_limit_poll(ShOnlineLimit *ol, int64_t now_ms, bool force);

/* =========================================================================
 * B6. Keyring, Signed Identity Cookies (id1.*) & Match Receipts (rc1.*)
 * ========================================================================= */

typedef struct ShKeyGen {
    char    label[SH_KEY_LABEL_MAX + 1];
    uint8_t key[SH_SHA256_BLOCK_SIZE];
    size_t  key_len;
} ShKeyGen;

typedef struct ShKeyring {
    ShKeyGen gens[SH_KEYRING_MAX_KEYS];
    size_t   count; /* 1 or 2; gens[0] signs, both verify */
    bool     ephemeral;
} ShKeyring;

/* Initializes a keyring with 1 active generation (key_len >= 32). */
SH_API bool sh_keyring_init(
    ShKeyring *ring, const char *label, const uint8_t *key, size_t key_len);

/* Adds a previous accepted generation (max 2 total, unique labels). */
SH_API bool sh_keyring_add_previous(
    ShKeyring *ring, const char *label, const uint8_t *key, size_t key_len);

/* Rotates a new signing key into slot 0, keeping the previous slot 0 in slot 1. */
SH_API bool sh_keyring_rotate(
    ShKeyring *ring, const char *new_label, const uint8_t *new_key, size_t new_key_len);

/* Parses a keyring file text ("<label> <base64/base64url key>" per line, '#' comments). */
SH_API bool sh_keyring_parse(ShKeyring *ring, const char *text, size_t text_len);

typedef struct ShIdentity {
    char    token[SH_IDENTITY_MAX_LEN + 1];
    char    k[SH_KEY_LABEL_MAX + 1];
    char    id[23];
    char    sub[23];
    int64_t iat;
} ShIdentity;

/* Issues a new id1.* token (prev == NULL) or re-signs prev with the current key
 * while preserving prev->id and prev->sub. opt_id16 may be NULL (CSPRNG). */
SH_API bool sh_identity_issue(
    const ShKeyring *ring,
    const ShIdentity *prev,
    int64_t now_ms,
    const uint8_t *opt_id16,
    ShIdentity *out_id);

/* Verifies an id1.* token against any generation in ring (iat <= now_ms + 60000). */
SH_API bool sh_identity_verify(
    const ShKeyring *ring,
    const char *token, size_t token_len,
    int64_t now_ms,
    ShIdentity *out_id);

typedef struct ShReceipt {
    char    k[SH_KEY_LABEL_MAX + 1];
    char    sub[23];
    char    rec[17];
    char    mode[8];  /* "solo" or "coop" */
    char    diff[16]; /* "FUNNY" | "NORMAL" | "HARD" | "ABYSS" */
    char    ver[64];  /* ^[a-z0-9]{1,32}(@[A-Za-z0-9_]{1,16})?$ */
    uint8_t w;        /* 0 or 1 */
    uint8_t rp;       /* 0..99 */
    uint8_t tr;       /* 0..99 */
    uint8_t ai;       /* 0 or 1 */
    uint8_t mod;      /* 0 or 1 */
    uint8_t elo;      /* 0 or 1 */
    int64_t at;       /* ms */
} ShReceipt;

/* Signs a 15-field rc1.* match receipt under ring->gens[0].
 * If fields->rec[0] == '\0', generates 12 random bytes -> 16-char b64url match ref.
 * Returns length (excluding NUL), or 0 on error. */
SH_API size_t sh_receipt_issue(
    const ShKeyring *ring,
    const ShReceipt *fields,
    int64_t now_ms,
    char *out_rc, size_t out_cap);

/* Verifies a 15-field rc1.* match receipt under any generation in ring (at <= now_ms + 60000). */
SH_API bool sh_receipt_verify(
    const ShKeyring *ring,
    const char *rc, size_t rc_len,
    int64_t now_ms,
    ShReceipt *out_fields);

/* =========================================================================
 * B7. 24 KiB Cluster Receipt Chunker (end.chunk / end.commit)
 * ========================================================================= */

typedef struct ShReceiptChunkMeta {
    char     assignment_id[SH_TICKET_MAX_STR + 1];
    char     node_generation[SH_TICKET_MAX_STR + 1];
    int64_t  actor_generation;
    uint32_t parts;
    uint32_t total_bytes;
    char     sha256[SH_SHA256_HEX_SIZE + 1];
} ShReceiptChunkMeta;

typedef enum ShReceiptChunkStatus {
    SH_CHUNK_OK          = 0,
    SH_CHUNK_DUPLICATE   = 1,
    SH_CHUNK_BAD_REQUEST = 2,
    SH_CHUNK_CONFLICT    = 3,
    SH_CHUNK_NOT_READY   = 4,
    SH_CHUNK_BUSY        = 5
} ShReceiptChunkStatus;

typedef struct ShReceiptChunkRecord ShReceiptChunkRecord;

typedef struct ShReceiptChunker {
    ShReceiptChunkRecord *records;
    uint32_t              max_records;
    uint32_t              active_records;
    size_t                max_buffered_bytes;
    size_t                buffered_bytes;
    int64_t               ttl_ms;
} ShReceiptChunker;

/* Prepares metadata (parts, total_bytes, full-payload SHA-256) for a UTF-8 DTO (<= 2 MiB). */
SH_API bool sh_receipt_chunker_prepare(
    const char *assignment_id,
    const char *node_generation,
    int64_t actor_generation,
    const uint8_t *payload, size_t payload_len,
    ShReceiptChunkMeta *out_meta);

/* Encodes part_index slice (24576 B) into unpadded base64url. Returns encoded length or 0. */
SH_API size_t sh_receipt_chunker_slice(
    const uint8_t *payload, size_t payload_len,
    uint32_t part_index,
    char *out_b64url, size_t out_cap);

/* Initializes the receiving receipt chunker / tombstone cache.
 * Zero values default to ttl=15000ms, max_records=1024, max_buffered=64 MiB. */
SH_API bool sh_receipt_chunker_init(
    ShReceiptChunker *rc,
    int64_t ttl_ms,
    uint32_t max_records,
    size_t max_buffered_bytes);

SH_API void sh_receipt_chunker_destroy(ShReceiptChunker *rc);

/* Sweeps expired receiving records and tombstones (until_ms <= now_ms). */
SH_API void sh_receipt_chunker_sweep(ShReceiptChunker *rc, int64_t now_ms);

/* Ingests one end.chunk slice (canonical 24 KiB base64url). */
SH_API ShReceiptChunkStatus sh_receipt_chunker_put_chunk(
    ShReceiptChunker *rc,
    const char *node_id,
    const ShReceiptChunkMeta *meta,
    uint32_t part_index,
    const char *b64url_data, size_t b64url_len,
    int64_t now_ms);

/* Commits a completed receipt (end.commit): verifies full-payload SHA-256 and strict UTF-8,
 * outputs assembled payload (if out_payload != NULL), and installs an idempotent tombstone. */
SH_API ShReceiptChunkStatus sh_receipt_chunker_commit(
    ShReceiptChunker *rc,
    const char *node_id,
    const ShReceiptChunkMeta *meta,
    int64_t now_ms,
    uint8_t *out_payload, size_t out_cap,
    size_t *out_len);

SH_API void sh_receipt_chunker_stats(
    const ShReceiptChunker *rc,
    size_t *out_buffered_bytes,
    uint32_t *out_receiving,
    uint32_t *out_tombstones);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_CLUSTER_H */
