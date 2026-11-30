#define _GNU_SOURCE

#include "stronghold/sh_deflate.h"

#include <ctype.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Frozen Standard zlib ABI (Zero Compile-Time <zlib.h> / -lz Dependency)
 * ========================================================================= */

#define SH_Z_NO_FLUSH          0
#define SH_Z_SYNC_FLUSH        2
#define SH_Z_FINISH            4

#define SH_Z_OK                0
#define SH_Z_STREAM_END        1
#define SH_Z_BUF_ERROR        (-5)

#define SH_Z_DEFLATED          8
#define SH_Z_DEFAULT_STRATEGY  0

typedef void *(*sh_z_alloc_fn)(void *opaque, unsigned int items, unsigned int size);
typedef void  (*sh_z_free_fn)(void *opaque, void *address);

typedef struct sh_z_stream {
    const unsigned char *next_in;
    unsigned int         avail_in;
    unsigned long        total_in;

    unsigned char       *next_out;
    unsigned int         avail_out;
    unsigned long        total_out;

    const char          *msg;
    void                *state;

    sh_z_alloc_fn        zalloc;
    sh_z_free_fn         zfree;
    void                *opaque;

    int                  data_type;
    unsigned long        adler;
    unsigned long        reserved;
} sh_z_stream;

typedef const char *(*sh_fn_zlibVersion)(void);
typedef int (*sh_fn_deflateInit2)(sh_z_stream *, int, int, int, int, int, const char *, int);
typedef int (*sh_fn_deflate)(sh_z_stream *, int);
typedef int (*sh_fn_deflateReset)(sh_z_stream *);
typedef int (*sh_fn_deflateEnd)(sh_z_stream *);
typedef int (*sh_fn_inflateInit2)(sh_z_stream *, int, const char *, int);
typedef int (*sh_fn_inflate)(sh_z_stream *, int);
typedef int (*sh_fn_inflateReset)(sh_z_stream *);
typedef int (*sh_fn_inflateEnd)(sh_z_stream *);

typedef struct ShZlibApi {
    void              *handle;
    const char        *version;
    sh_fn_zlibVersion  zlibVersion;
    sh_fn_deflateInit2 deflateInit2_;
    sh_fn_deflate      deflate;
    sh_fn_deflateReset deflateReset;
    sh_fn_deflateEnd   deflateEnd;
    sh_fn_inflateInit2 inflateInit2_;
    sh_fn_inflate      inflate;
    sh_fn_inflateReset inflateReset;
    sh_fn_inflateEnd   inflateEnd;
    bool               loaded;
} ShZlibApi;

static ShZlibApi      g_zlib;
static pthread_once_t g_zlib_once = PTHREAD_ONCE_INIT;

static bool load_sym(void *handle, const char *name, void *fn_dst) {
    void *sym = dlsym(handle, name);
    if (!sym) return false;
    memcpy(fn_dst, &sym, sizeof(sym));
    return true;
}

static void zlib_init_once(void) {
    memset(&g_zlib, 0, sizeof(g_zlib));

    void *h = dlopen("libz.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!h) {
        h = dlopen("libz.so", RTLD_LAZY | RTLD_LOCAL);
    }
    if (!h) return;

    bool ok =
        load_sym(h, "zlibVersion",   &g_zlib.zlibVersion)   &&
        load_sym(h, "deflateInit2_", &g_zlib.deflateInit2_) &&
        load_sym(h, "deflate",       &g_zlib.deflate)       &&
        load_sym(h, "deflateReset",  &g_zlib.deflateReset)  &&
        load_sym(h, "deflateEnd",    &g_zlib.deflateEnd)    &&
        load_sym(h, "inflateInit2_", &g_zlib.inflateInit2_) &&
        load_sym(h, "inflate",       &g_zlib.inflate)       &&
        load_sym(h, "inflateReset",  &g_zlib.inflateReset)  &&
        load_sym(h, "inflateEnd",    &g_zlib.inflateEnd);

    if (!ok) {
        dlclose(h);
        memset(&g_zlib, 0, sizeof(g_zlib));
        return;
    }

    const char *ver = g_zlib.zlibVersion();
    if (!ver || !ver[0]) {
        dlclose(h);
        memset(&g_zlib, 0, sizeof(g_zlib));
        return;
    }

    g_zlib.handle = h;
    g_zlib.version = ver;
    g_zlib.loaded = true;
}

SH_API bool sh_deflate_available(void) {
    pthread_once(&g_zlib_once, zlib_init_once);
    return g_zlib.loaded;
}

/* =========================================================================
 * RFC 7692 Sec-WebSocket-Extensions Negotiation
 * ========================================================================= */

static void trim_slice(const char **p, const char **e) {
    while (*p < *e && (**p == ' ' || **p == '\t')) (*p)++;
    while (*e > *p && ((*e)[-1] == ' ' || (*e)[-1] == '\t')) (*e)--;
}

static bool parse_window_bits(const char *val, size_t len, uint8_t min_wb, uint8_t max_wb, uint8_t *out) {
    if (!val || len == 0u) return false;
    /* Strip optional surrounding double quotes per RFC 7692 Section 7.1 */
    if (len >= 2u && val[0] == '"' && val[len - 1u] == '"') {
        val++;
        len -= 2u;
    }
    if (len == 0u || len > 2u) return false;
    if (len == 2u && val[0] == '0') return false; /* no leading zero */
    unsigned v = 0u;
    for (size_t i = 0u; i < len; i++) {
        if (val[i] < '0' || val[i] > '9') return false;
        v = v * 10u + (unsigned)(val[i] - '0');
    }
    if (v < (unsigned)min_wb || v > (unsigned)max_wb) return false;
    *out = (uint8_t)v;
    return true;
}

SH_API bool sh_ws_deflate_negotiate(
    const char *ext_hdr,
    bool server_enabled,
    ShWsDeflateOffer *out,
    char *resp_hdr,
    size_t resp_cap)
{
    if (out) {
        memset(out, 0, sizeof(*out));
        out->server_max_window_bits = SH_DEFLATE_MAX_WINDOW_BITS;
        out->client_max_window_bits = SH_DEFLATE_MAX_WINDOW_BITS;
    }
    if (resp_hdr && resp_cap > 0u) {
        resp_hdr[0] = '\0';
    }
    if (!server_enabled || !ext_hdr || !ext_hdr[0] || !sh_deflate_available()) {
        return false;
    }

    const char *p = ext_hdr;
    while (*p) {
        /* Split comma-separated extension offers (respecting quoted values) */
        const char *offer_start = p;
        bool in_quotes = false;
        while (*p && (*p != ',' || in_quotes)) {
            if (*p == '"' && (p == offer_start || p[-1] != '\\')) {
                in_quotes = !in_quotes;
            }
            p++;
        }
        const char *offer_end = p;
        if (*p == ',') p++;

        trim_slice(&offer_start, &offer_end);
        if (offer_start >= offer_end) continue;

        /* Extract extension name up to first ';' */
        const char *semi = (const char *)memchr(offer_start, ';', (size_t)(offer_end - offer_start));
        const char *name_end = semi ? semi : offer_end;
        const char *name_start = offer_start;
        trim_slice(&name_start, &name_end);

        size_t name_len = (size_t)(name_end - name_start);
        if (name_len != 18u || strncasecmp(name_start, "permessage-deflate", 18u) != 0) {
            continue;
        }

        if (out) out->offered = true;

        bool valid = true;
        bool seen_srv_nct = false;
        bool seen_cli_nct = false;
        bool seen_srv_wb = false;
        bool seen_cli_wb = false;
        uint8_t srv_wb = SH_DEFLATE_MAX_WINDOW_BITS;
        uint8_t cli_wb = SH_DEFLATE_MAX_WINDOW_BITS;

        const char *param = semi ? (semi + 1) : offer_end;
        while (param < offer_end && valid) {
            const char *pstart = param;
            bool pq = false;
            while (param < offer_end && (*param != ';' || pq)) {
                if (*param == '"' && (param == pstart || param[-1] != '\\')) {
                    pq = !pq;
                }
                param++;
            }
            const char *pend = param;
            if (param < offer_end && *param == ';') param++;

            trim_slice(&pstart, &pend);
            if (pstart >= pend) continue;

            const char *eq = (const char *)memchr(pstart, '=', (size_t)(pend - pstart));
            const char *kstart = pstart;
            const char *kend = eq ? eq : pend;
            trim_slice(&kstart, &kend);
            size_t klen = (size_t)(kend - kstart);

            const char *vstart = eq ? (eq + 1) : NULL;
            const char *vend = eq ? pend : NULL;
            if (eq) trim_slice(&vstart, &vend);
            size_t vlen = eq ? (size_t)(vend - vstart) : 0u;

            if (klen == 26u && strncasecmp(kstart, "server_no_context_takeover", 26u) == 0) {
                if (seen_srv_nct || eq != NULL) { valid = false; break; }
                seen_srv_nct = true;
            } else if (klen == 26u && strncasecmp(kstart, "client_no_context_takeover", 26u) == 0) {
                if (seen_cli_nct || eq != NULL) { valid = false; break; }
                seen_cli_nct = true;
            } else if (klen == 22u && strncasecmp(kstart, "server_max_window_bits", 22u) == 0) {
                if (seen_srv_wb || eq == NULL ||
                    !parse_window_bits(vstart, vlen, SH_DEFLATE_MIN_WINDOW_BITS, SH_DEFLATE_MAX_WINDOW_BITS, &srv_wb)) {
                    valid = false;
                    break;
                }
                seen_srv_wb = true;
            } else if (klen == 22u && strncasecmp(kstart, "client_max_window_bits", 22u) == 0) {
                if (seen_cli_wb) { valid = false; break; }
                if (eq != NULL) {
                    if (!parse_window_bits(vstart, vlen, 8u, SH_DEFLATE_MAX_WINDOW_BITS, &cli_wb)) {
                        valid = false;
                        break;
                    }
                }
                seen_cli_wb = true;
            } else {
                /* Unknown parameter invalidates this offer per RFC 7692 Section 7.1 */
                valid = false;
                break;
            }
        }

        if (!valid) continue;

        /* Negotiate stateless mode: zero per-socket zlib context retention */
        if (resp_hdr && resp_cap > 0u) {
            int n = 0;
            if (seen_srv_wb) {
                n = snprintf(
                    resp_hdr, resp_cap,
                    "permessage-deflate; server_no_context_takeover; client_no_context_takeover; "
                    "server_max_window_bits=%u",
                    (unsigned)srv_wb);
            } else {
                n = snprintf(
                    resp_hdr, resp_cap,
                    "permessage-deflate; server_no_context_takeover; client_no_context_takeover");
            }
            if (n <= 0 || (size_t)n >= resp_cap) {
                resp_hdr[0] = '\0';
                return false;
            }
        }

        if (out) {
            out->offered = true;
            out->negotiated = true;
            out->server_no_context_takeover = true;
            out->client_no_context_takeover = true;
            out->has_server_max_window_bits = seen_srv_wb;
            out->server_max_window_bits = srv_wb;
            out->client_max_window_bits = cli_wb;
        }
        return true;
    }

    return false;
}

/* =========================================================================
 * ShWsDeflateCtx Lifecycle & Compress / Decompress
 * ========================================================================= */

struct ShWsDeflateCtx {
    sh_z_stream def;
    sh_z_stream inf;
    bool        def_init;
    bool        inf_init;
    bool        server_no_context_takeover;
    bool        client_no_context_takeover;
    uint8_t     server_max_window_bits;
};

SH_API ShWsDeflateCtx *sh_ws_deflate_create(const ShWsDeflateOffer *offer) {
    if (!sh_deflate_available()) return NULL;

    ShWsDeflateCtx *ctx = (ShWsDeflateCtx *)calloc(1, sizeof(ShWsDeflateCtx));
    if (!ctx) return NULL;

    uint8_t wb = SH_DEFLATE_MAX_WINDOW_BITS;
    bool srv_nct = true;
    bool cli_nct = true;
    if (offer) {
        if (offer->server_max_window_bits >= SH_DEFLATE_MIN_WINDOW_BITS &&
            offer->server_max_window_bits <= SH_DEFLATE_MAX_WINDOW_BITS) {
            wb = offer->server_max_window_bits;
        }
        srv_nct = offer->server_no_context_takeover;
        cli_nct = offer->client_no_context_takeover;
    }

    ctx->server_no_context_takeover = srv_nct;
    ctx->client_no_context_takeover = cli_nct;
    ctx->server_max_window_bits = wb;

    int rc = g_zlib.deflateInit2_(
        &ctx->def,
        SH_DEFLATE_DEFAULT_LEVEL,
        SH_Z_DEFLATED,
        -(int)wb,
        SH_DEFLATE_DEFAULT_MEM_LEVEL,
        SH_Z_DEFAULT_STRATEGY,
        g_zlib.version,
        (int)sizeof(sh_z_stream));
    if (rc != SH_Z_OK) {
        free(ctx);
        return NULL;
    }
    ctx->def_init = true;

    rc = g_zlib.inflateInit2_(
        &ctx->inf,
        -(int)SH_DEFLATE_MAX_WINDOW_BITS,
        g_zlib.version,
        (int)sizeof(sh_z_stream));
    if (rc != SH_Z_OK) {
        g_zlib.deflateEnd(&ctx->def);
        free(ctx);
        return NULL;
    }
    ctx->inf_init = true;

    return ctx;
}

SH_API void sh_ws_deflate_destroy(ShWsDeflateCtx *ctx) {
    if (!ctx) return;
    if (g_zlib.loaded) {
        if (ctx->def_init) g_zlib.deflateEnd(&ctx->def);
        if (ctx->inf_init) g_zlib.inflateEnd(&ctx->inf);
    }
    free(ctx);
}

SH_API ShDeflateStatus sh_ws_deflate_compress(
    ShWsDeflateCtx *ctx,
    const uint8_t *in,
    size_t in_len,
    uint8_t *out,
    size_t out_cap,
    size_t *out_len)
{
    if (!g_zlib.loaded) return SH_DEFLATE_UNAVAILABLE;
    if (!ctx || !ctx->def_init || !out || !out_len || (in_len > 0u && !in) || out_cap < 8u) {
        return SH_DEFLATE_ERR_ARGS;
    }
    if (in_len > UINT32_MAX || out_cap > UINT32_MAX) {
        return SH_DEFLATE_ERR_ARGS;
    }

    *out_len = 0u;

    /* RFC 7692 Section 7.2.3.6: empty payload compresses to single 0x00 octet */
    if (in_len == 0u) {
        out[0] = 0x00u;
        *out_len = 1u;
        if (ctx->server_no_context_takeover) {
            (void)g_zlib.deflateReset(&ctx->def);
        }
        return SH_DEFLATE_OK;
    }

    ctx->def.next_in = in;
    ctx->def.avail_in = (unsigned int)in_len;
    ctx->def.next_out = out;
    ctx->def.avail_out = (unsigned int)out_cap;

    int rc = g_zlib.deflate(&ctx->def, SH_Z_SYNC_FLUSH);
    if (rc != SH_Z_OK && rc != SH_Z_STREAM_END) {
        (void)g_zlib.deflateReset(&ctx->def);
        return SH_DEFLATE_ERR_STREAM;
    }
    /* If avail_out reached 0 or input remains, output buffer was too small */
    if (ctx->def.avail_in > 0u || ctx->def.avail_out == 0u) {
        (void)g_zlib.deflateReset(&ctx->def);
        return SH_DEFLATE_BUF_SMALL;
    }

    size_t produced = out_cap - (size_t)ctx->def.avail_out;
    /* Strip RFC 7692 trailing 4-byte sync flush marker 0x00 0x00 0xff 0xff */
    if (produced >= 4u &&
        out[produced - 4u] == 0x00u &&
        out[produced - 3u] == 0x00u &&
        out[produced - 2u] == 0xffu &&
        out[produced - 1u] == 0xffu) {
        produced -= 4u;
    }

    if (ctx->server_no_context_takeover) {
        (void)g_zlib.deflateReset(&ctx->def);
    }

    *out_len = produced;
    return SH_DEFLATE_OK;
}

SH_API ShDeflateStatus sh_ws_deflate_decompress(
    ShWsDeflateCtx *ctx,
    const uint8_t *in,
    size_t in_len,
    uint8_t *out,
    size_t out_cap,
    size_t max_out_len,
    size_t *out_len)
{
    if (!g_zlib.loaded) return SH_DEFLATE_UNAVAILABLE;
    if (!ctx || !ctx->inf_init || !out || !out_len || (in_len > 0u && !in) || out_cap == 0u) {
        return SH_DEFLATE_ERR_ARGS;
    }
    if (in_len > UINT32_MAX || out_cap > UINT32_MAX) {
        return SH_DEFLATE_ERR_ARGS;
    }

    *out_len = 0u;
    size_t limit = out_cap;
    bool enforce_max = false;
    if (max_out_len > 0u && max_out_len <= out_cap) {
        limit = max_out_len;
        enforce_max = true;
    } else if (max_out_len > 0u && max_out_len > out_cap) {
        limit = out_cap;
        enforce_max = false;
    }

    size_t produced = 0u;
    bool stream_done = false;

    /* Stage 1: inflate compressed payload bytes */
    if (in_len > 0u) {
        ctx->inf.next_in = in;
        ctx->inf.avail_in = (unsigned int)in_len;

        while (ctx->inf.avail_in > 0u) {
            if (produced < limit) {
                ctx->inf.next_out = out + produced;
                ctx->inf.avail_out = (unsigned int)(limit - produced);
                int rc = g_zlib.inflate(&ctx->inf, SH_Z_NO_FLUSH);
                produced = limit - (size_t)ctx->inf.avail_out;
                if (rc == SH_Z_STREAM_END) {
                    stream_done = true;
                    break;
                }
                if (rc == SH_Z_BUF_ERROR) {
                    if (produced == limit) continue;
                    break;
                }
                if (rc != SH_Z_OK) {
                    (void)g_zlib.inflateReset(&ctx->inf);
                    return SH_DEFLATE_ERR_STREAM;
                }
            } else {
                uint8_t probe = 0u;
                ctx->inf.next_out = &probe;
                ctx->inf.avail_out = 1u;
                int rc = g_zlib.inflate(&ctx->inf, SH_Z_NO_FLUSH);
                if (ctx->inf.avail_out == 0u) {
                    (void)g_zlib.inflateReset(&ctx->inf);
                    return enforce_max ? SH_DEFLATE_TOO_LARGE : SH_DEFLATE_BUF_SMALL;
                }
                if (rc == SH_Z_STREAM_END) {
                    stream_done = true;
                    break;
                }
                if (rc == SH_Z_BUF_ERROR) {
                    break;
                }
                if (rc != SH_Z_OK) {
                    (void)g_zlib.inflateReset(&ctx->inf);
                    return SH_DEFLATE_ERR_STREAM;
                }
            }
        }
    }

    /* Stage 2: append RFC 7692 4-byte sync flush trailer 0x00 0x00 0xff 0xff */
    if (!stream_done) {
        static const uint8_t trailer[4] = { 0x00u, 0x00u, 0xffu, 0xffu };
        ctx->inf.next_in = trailer;
        ctx->inf.avail_in = 4u;

        for (int iter = 0; iter < 16; iter++) {
            if (produced < limit) {
                ctx->inf.next_out = out + produced;
                ctx->inf.avail_out = (unsigned int)(limit - produced);
                int rc = g_zlib.inflate(&ctx->inf, SH_Z_SYNC_FLUSH);
                produced = limit - (size_t)ctx->inf.avail_out;
                if (rc == SH_Z_STREAM_END) {
                    break;
                }
                if (rc == SH_Z_BUF_ERROR) {
                    if (produced == limit && ctx->inf.avail_in > 0u) continue;
                    break;
                }
                if (rc != SH_Z_OK) {
                    (void)g_zlib.inflateReset(&ctx->inf);
                    return SH_DEFLATE_ERR_STREAM;
                }
                if (ctx->inf.avail_in == 0u && ctx->inf.avail_out > 0u) {
                    break;
                }
            } else {
                uint8_t probe = 0u;
                ctx->inf.next_out = &probe;
                ctx->inf.avail_out = 1u;
                int rc = g_zlib.inflate(&ctx->inf, SH_Z_SYNC_FLUSH);
                if (ctx->inf.avail_out == 0u) {
                    (void)g_zlib.inflateReset(&ctx->inf);
                    return enforce_max ? SH_DEFLATE_TOO_LARGE : SH_DEFLATE_BUF_SMALL;
                }
                if (rc == SH_Z_STREAM_END || rc == SH_Z_BUF_ERROR) {
                    break;
                }
                if (rc != SH_Z_OK) {
                    (void)g_zlib.inflateReset(&ctx->inf);
                    return SH_DEFLATE_ERR_STREAM;
                }
                if (ctx->inf.avail_in == 0u) {
                    break;
                }
            }
        }
    }

    if (ctx->client_no_context_takeover) {
        (void)g_zlib.inflateReset(&ctx->inf);
    }

    *out_len = produced;
    return SH_DEFLATE_OK;
}
