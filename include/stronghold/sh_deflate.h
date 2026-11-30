#ifndef STRONGHOLD_SH_DEFLATE_H
#define STRONGHOLD_SH_DEFLATE_H

/* =========================================================================
 * sh_deflate.h — RFC 7692 WebSocket permessage-deflate Extension Codec
 *
 * Zero compile-time external dependencies: dynamically loads libz.so.1 at
 * runtime via POSIX dlopen/dlsym using the frozen standard z_stream ABI.
 * Supports stateless server_no_context_takeover + client_no_context_takeover
 * mode (eliminating per-socket 144 KiB zlib state across tens of thousands
 * of concurrent WebSocket connections).
 * ========================================================================= */

#include "stronghold/sh_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SH_DEFLATE_DEFAULT_MAX_OUT    65536u
#define SH_DEFLATE_DEFAULT_LEVEL      6
#define SH_DEFLATE_DEFAULT_MEM_LEVEL  5
#define SH_DEFLATE_MIN_WINDOW_BITS    9u
#define SH_DEFLATE_MAX_WINDOW_BITS    15u

typedef enum ShDeflateStatus {
    SH_DEFLATE_OK          =  0,
    SH_DEFLATE_UNAVAILABLE = -1,
    SH_DEFLATE_ERR_ARGS    = -2,
    SH_DEFLATE_ERR_INIT    = -3,
    SH_DEFLATE_ERR_STREAM  = -4,
    SH_DEFLATE_BUF_SMALL   = -5,
    SH_DEFLATE_TOO_LARGE   = -6
} ShDeflateStatus;

typedef struct ShWsDeflateOffer {
    bool    offered;
    bool    negotiated;
    bool    server_no_context_takeover;
    bool    client_no_context_takeover;
    bool    has_server_max_window_bits;
    uint8_t server_max_window_bits; /* 9..15, default 15 */
    uint8_t client_max_window_bits; /* 8..15, default 15 */
} ShWsDeflateOffer;

typedef struct ShWsDeflateCtx ShWsDeflateCtx;

/* Returns true if libz.so.1 was successfully loaded via dlopen/dlsym. */
SH_API bool sh_deflate_available(void);

/* Parses Sec-WebSocket-Extensions header and negotiates RFC 7692 permessage-deflate.
 * Uses stateless server_no_context_takeover + client_no_context_takeover mode,
 * supports server_max_window_bits (9..15) if requested, and never echoes a
 * valueless client_max_window_bits parameter.
 * Returns true if permessage-deflate was negotiated and resp_hdr was populated. */
SH_API bool sh_ws_deflate_negotiate(
    const char *ext_hdr,
    bool server_enabled,
    ShWsDeflateOffer *out,
    char *resp_hdr,
    size_t resp_cap);

/* Allocates and initializes a raw deflate/inflate context (windowBits = -15
 * by default, level = 6, memLevel = 5). Pass offer == NULL for default
 * stateless (-15, server_no_context_takeover + client_no_context_takeover). */
SH_API ShWsDeflateCtx *sh_ws_deflate_create(const ShWsDeflateOffer *offer);

/* Releases zlib streams and frees context. */
SH_API void sh_ws_deflate_destroy(ShWsDeflateCtx *ctx);

/* Compresses a WebSocket message payload using raw deflate (Z_SYNC_FLUSH),
 * strips the trailing 4-byte 0x00 0x00 0xff 0xff sync marker, and resets
 * the deflate stream when server_no_context_takeover is active. */
SH_API ShDeflateStatus sh_ws_deflate_compress(
    ShWsDeflateCtx *ctx,
    const uint8_t *in,
    size_t in_len,
    uint8_t *out,
    size_t out_cap,
    size_t *out_len);

/* Decompresses an RFC 7692 message payload by appending 0x00 0x00 0xff 0xff
 * and running raw inflate (Z_SYNC_FLUSH), strictly enforcing max_out_len
 * (returns SH_DEFLATE_TOO_LARGE if exceeded) and resetting the inflate stream
 * when client_no_context_takeover is active. */
SH_API ShDeflateStatus sh_ws_deflate_decompress(
    ShWsDeflateCtx *ctx,
    const uint8_t *in,
    size_t in_len,
    uint8_t *out,
    size_t out_cap,
    size_t max_out_len,
    size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_DEFLATE_H */
