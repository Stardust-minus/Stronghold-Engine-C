#ifndef STRONGHOLD_SH_SETTINGS_H
#define STRONGHOLD_SH_SETTINGS_H

/* =========================================================================
 * sh_settings.h — Exact C23 Validation & Normalization for Player Settings
 *                 (room.loadout / ops, room.ownership, room.diy, room.skins,
 *                  room.card) and Live Language Packs (/packs/index.json)
 * ========================================================================= */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "stronghold/sh_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ShSettingsCatalog ShSettingsCatalog;

typedef bool (*ShIsKittedFn)(const void *ctx, const char *char_id);

/* Loads chess, backups.diy, and card-roster metadata from `version_data_dir`
 * (and root `card-roster.json` from `root_data_dir` if provided). */
SH_API ShSettingsCatalog *sh_settings_catalog_load(const char *version_data_dir,
                                                   const char *root_data_dir);
SH_API void sh_settings_catalog_destroy(ShSettingsCatalog *cat);

/* Validates & normalizes room.loadout { entries, ops? } against `cat`.
 * Returns true on success and allocates canonical JSON strings in *out_loadout_json / *out_ops_json
 * (caller must free; NULL means empty {}).
 * On error, writes "BAD_MSG" or "BAD_TARGET" into err_code (size >= 16). */
SH_API bool sh_settings_check_loadout(
    const ShSettingsCatalog *cat,
    const uint8_t *entries_json, size_t entries_len,
    const uint8_t *ops_json, size_t ops_len,
    char **out_loadout_json,
    char **out_ops_json,
    char *err_code, size_t err_code_cap,
    char *err_detail, size_t err_detail_cap);

/* Validates & filters room.ownership { notOwned } leniently.
 * Returns true on success and allocates sorted deduped JSON array string in *out_json (caller frees). */
SH_API bool sh_settings_check_ownership(
    const ShSettingsCatalog *cat,
    const uint8_t *list_json, size_t list_len,
    char **out_json,
    char *err_code, size_t err_code_cap);

/* Validates & filters room.diy { picks } leniently against version slots, prototypes, kitted registry & collab.
 * Returns true on success and allocates canonical JSON object string in *out_json (caller frees). */
SH_API bool sh_settings_check_diy(
    const ShSettingsCatalog *cat,
    const uint8_t *picks_json, size_t picks_len,
    ShIsKittedFn is_kitted, const void *kitted_ctx,
    bool collab_on,
    char **out_json,
    char *err_code, size_t err_code_cap);

/* Validates room.skins { choices } structure and returns canonical JSON string (caller frees). */
SH_API bool sh_settings_check_skins(
    const uint8_t *choices_json, size_t choices_len,
    char **out_json,
    char *err_code, size_t err_code_cap);

/* Validates room.card charId / avatar / look / avatarLook against cross-period roster & version chess. */
SH_API bool sh_settings_card_char_allowed(const ShSettingsCatalog *cat, const char *char_id);
SH_API bool sh_settings_card_avatar_allowed(const ShSettingsCatalog *cat, const char *avatar_id);
SH_API bool sh_settings_card_look_fits(const char *char_id, const char *look);

/* Exact vanilla KITTED_CHARS list for welcome.diyKitted and room.diy validation. */
SH_API bool sh_settings_is_kitted_char(const char *char_id);
SH_API char *sh_settings_diy_kitted_json_alloc(size_t *out_len);

/* Builds live /packs/index.json from public/i18n/ and packs/ directories. Returns bytes written or -1. */
SH_API int32_t sh_packs_emit_index_json(const char *public_dir, const char *packs_dir,
                                        char *out_buf, size_t out_cap);

/* Resolves GET /packs/<pack_id>/<rel> strictly to files listed in the pack's manifest (or public/i18n). */
SH_API bool sh_packs_resolve_file(const char *public_dir, const char *packs_dir,
                                  const char *pack_id, const char *rel,
                                  char *out_abs, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_SETTINGS_H */
