#ifndef STRONGHOLD_SH_VERSIONS_H
#define STRONGHOLD_SH_VERSIONS_H

/* =========================================================================
 * sh_versions.h — Official Multi-Version Content Registry & /cs/ Manifests
 *
 * Implements bit-exact parity with shared/versions.js, server/versions.js,
 * and server/plugins/identity.js:
 *   - 5 official versions in canonical registry order:
 *       0: act2autochess         (第二期下半, covenant, default data/)
 *       1: act2autochess@V2_1    (第二期上半, covenant, data/versions/act2autochess-v2_1/)
 *       2: act1autochess         (第一期下半, covenant, data/versions/act1autochess/)
 *       3: act1autochess@V1_1    (第一期上半, covenant, data/versions/act1autochess-v1_1/)
 *       4: act3autochess@V3_1    (规程·序列Ⅰ, regulation, data/versions/act3autochess-v3_1/)
 *   - Exact SHA-256 content hash `cs` over /sim/ .js, /shared/ .js, /data.js,
 *     and gameplay data JSON files (matching shared/plugins/identity.js 64/64 hex).
 *   - Serves /cs/<cs16>/index.json, /cs/<cs16>/bounds/official.json, and
 *     enforces enabled-only access to /data/versions/<slug>/.
 *   - Lazy per-version ShDataStore loading (0 loaded while idle at boot).
 * ========================================================================= */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "stronghold/sh_types.h"

struct ShDataStore;

#ifdef __cplusplus
extern "C" {
#endif

#define SH_OFFICIAL_VERSION_COUNT 5u
#define SH_VERSION_MAX_MODES      40u
#define SH_APP_VERSION_STR        "0.4.1"
#define SH_DEFAULT_VERSION_ID     "act2autochess"
#define SH_LOBBY_DEFAULT_VER_ID   "act3autochess@V3_1"

/* Exact /data.js browser stand-in bytes (matches server/http/static.js DATA_SHIM_JS). */
SH_API const char *sh_data_shim_js(size_t *out_len);

typedef struct ShVersionModeInfo {
    char    id[48];
    uint8_t is_multi;    /* 0 = SINGLE (solo), 1 = MULTI (coop) */
    uint8_t difficulty;  /* 0=FUNNY, 1=NORMAL, 2=HARD, 3=ABYSS, 4=FAST */
    int32_t sort_id;
    char    name[64];
} ShVersionModeInfo;

typedef struct ShVersionEntry {
    char     id[48];
    char     slug[48];
    char     dir_rel[96];     /* "" for default, else "versions/<slug>/" */
    char     abs_dir[4096];   /* resolved absolute data dir on disk */
    char     family[24];      /* "covenant" or "regulation" */
    char     label[48];       /* UTF-8 Chinese label */
    char     cs[65];          /* 64-hex content hash */
    bool     enabled;
    bool     is_default_ver;  /* true iff id == "act2autochess" */
    bool     has_en_i18n;     /* data/versions/<slug>/i18n/en.json exists */
    bool     solo_timed;      /* config.version.rules.soloTimed == true */
    bool     equip_hand;      /* config.version.rules.equipHand == true */
    bool     bond_draw_reg;   /* config.version.rules.bondDraw == "regulation" */
    bool     laddered_solo;   /* true for act3autochess@V3_1 solo */
    bool     laddered_coop;
    uint32_t mode_count;
    ShVersionModeInfo modes[SH_VERSION_MAX_MODES];
    bool     load_failed;
    struct ShDataStore *ds;   /* lazily loaded for non-default versions */
} ShVersionEntry;

typedef struct ShVersionSets ShVersionSets;

/* Creates the official version registry & computes vanilla + enabled version `cs` hashes.
 *   enabled_csv: NULL / "" / "all" -> all 5 versions; otherwise comma-separated ids.
 *   default_id:  NULL / "" -> LOBBY_DEFAULT_VERSION if enabled, else DEFAULT_VERSION, else first enabled.
 *   default_ds:  borrowed pointer to already-loaded default ShDataStore (may be NULL). */
SH_API ShVersionSets *sh_versions_create(
    const char *data_dir,
    const char *shared_dir,
    const char *sim_dir,
    const char *enabled_csv,
    const char *default_id,
    struct ShDataStore *default_ds);

SH_API void sh_versions_destroy(ShVersionSets *vs);

SH_API const char *sh_versions_vanilla_cs(const ShVersionSets *vs);
SH_API const char *sh_versions_default_id(const ShVersionSets *vs);
SH_API bool        sh_versions_has_non_default(const ShVersionSets *vs);
SH_API uint32_t    sh_versions_loaded_count(const ShVersionSets *vs);

SH_API const ShVersionEntry *sh_versions_find(const ShVersionSets *vs, const char *id);
SH_API bool                  sh_versions_is_enabled(const ShVersionSets *vs, const char *id);
SH_API const char           *sh_versions_cs_of(const ShVersionSets *vs, const char *id);

/* Mode / difficulty helpers (parity with shared/versions.js & server/versions.js). */
SH_API bool    sh_versions_laddered(const ShVersionSets *vs, const char *id, uint8_t room_mode);
SH_API bool    sh_versions_solo_timed(const ShVersionSets *vs, const char *id);
SH_API bool    sh_versions_offers_diff(const ShVersionSets *vs, const char *id, uint8_t room_mode, uint8_t diff);
SH_API uint8_t sh_versions_fallback_diff(const ShVersionSets *vs, const char *id, uint8_t room_mode, uint8_t diff);
SH_API bool    sh_versions_resolve_mode_id(const ShVersionSets *vs, const char *id, uint8_t room_mode,
                                           const char *asked_mode_id, uint8_t diff,
                                           char *out_mode_id, size_t out_cap, uint8_t *out_diff);

/* Lazily loads & returns the ShDataStore for `id` (returns default_ds for act2autochess). */
SH_API struct ShDataStore *sh_versions_get_ds(ShVersionSets *vs, const char *id);

/* HTTP static gating for /data/<rel>: returns false iff path targets data/versions/ outside enabled dirs. */
SH_API bool sh_versions_data_path_allowed(const ShVersionSets *vs, const char *abs_path);

/* Serves /cs/<cs16>/<rel> (vanilla index.json, or enabled version index.json & bounds/official.json).
 * Returns true if found; outputs point to buffers owned by `vs` (valid until sh_versions_destroy). */
SH_API bool sh_versions_get_cs_file(
    ShVersionSets *vs,
    const char *cs16,
    const char *rel,
    const uint8_t **out_body,
    size_t *out_len,
    const char **out_etag,
    bool *out_immutable);

/* Emits JSON array for welcome.versions (returns bytes written, or 0 if only default version enabled). */
SH_API int32_t sh_versions_emit_welcome_array(const ShVersionSets *vs, char *buf, size_t cap);

/* Emits JSON object for /healthz "versions":{...} (returns bytes written, or 0 if only default enabled). */
SH_API int32_t sh_versions_emit_health_obj(const ShVersionSets *vs, uint32_t active_ver_matches,
                                           char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_VERSIONS_H */
