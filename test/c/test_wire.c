/* test/c/test_wire.c — Pure C23 tests & 3,000-battle benchmark for sh_wire */

#define _POSIX_C_SOURCE 200809L

#include "stronghold/sh_wire.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_pass = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
    g_pass++; \
} while (0)

/* =========================================================================
 * Strict RFC 8259 Recursive-Descent JSON Validator (Zero External Deps)
 * ========================================================================= */

typedef struct JsonCursor {
    const char *p;
} JsonCursor;

static void json_ws(JsonCursor *c) {
    while (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n') c->p++;
}

static bool json_parse_value(JsonCursor *c, int depth);

static bool json_parse_string(JsonCursor *c) {
    if (*c->p != '"') return false;
    c->p++;
    while (*c->p && *c->p != '"') {
        unsigned char ch = (unsigned char)*c->p;
        if (ch < 0x20u) return false;
        if (ch == '\\') {
            c->p++;
            char esc = *c->p;
            if (esc == '"' || esc == '\\' || esc == '/' || esc == 'b' ||
                esc == 'f' || esc == 'n' || esc == 'r' || esc == 't') {
                c->p++;
            } else if (esc == 'u') {
                c->p++;
                for (int i = 0; i < 4; i++) {
                    char h = *c->p++;
                    bool hex = (h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F');
                    if (!hex) return false;
                }
            } else {
                return false;
            }
        } else {
            c->p++;
        }
    }
    if (*c->p != '"') return false;
    c->p++;
    return true;
}

static bool json_parse_number(JsonCursor *c) {
    if (*c->p == '-') c->p++;
    if (*c->p == '0') {
        c->p++;
    } else if (*c->p >= '1' && *c->p <= '9') {
        while (*c->p >= '0' && *c->p <= '9') c->p++;
    } else {
        return false;
    }
    if (*c->p == '.') {
        c->p++;
        if (!(*c->p >= '0' && *c->p <= '9')) return false;
        while (*c->p >= '0' && *c->p <= '9') c->p++;
    }
    if (*c->p == 'e' || *c->p == 'E') {
        c->p++;
        if (*c->p == '+' || *c->p == '-') c->p++;
        if (!(*c->p >= '0' && *c->p <= '9')) return false;
        while (*c->p >= '0' && *c->p <= '9') c->p++;
    }
    return true;
}

static bool json_parse_array(JsonCursor *c, int depth) {
    if (*c->p != '[') return false;
    c->p++;
    json_ws(c);
    if (*c->p == ']') { c->p++; return true; }
    for (;;) {
        if (!json_parse_value(c, depth + 1)) return false;
        json_ws(c);
        if (*c->p == ',') { c->p++; json_ws(c); continue; }
        if (*c->p == ']') { c->p++; return true; }
        return false;
    }
}

static bool json_parse_object(JsonCursor *c, int depth) {
    if (*c->p != '{') return false;
    c->p++;
    json_ws(c);
    if (*c->p == '}') { c->p++; return true; }
    for (;;) {
        if (!json_parse_string(c)) return false;
        json_ws(c);
        if (*c->p != ':') return false;
        c->p++;
        if (!json_parse_value(c, depth + 1)) return false;
        json_ws(c);
        if (*c->p == ',') { c->p++; json_ws(c); continue; }
        if (*c->p == '}') { c->p++; return true; }
        return false;
    }
}

static bool json_parse_value(JsonCursor *c, int depth) {
    if (depth > 32) return false;
    json_ws(c);
    char ch = *c->p;
    if (ch == '{') return json_parse_object(c, depth);
    if (ch == '[') return json_parse_array(c, depth);
    if (ch == '"') return json_parse_string(c);
    if (ch == '-' || (ch >= '0' && ch <= '9')) return json_parse_number(c);
    if (strncmp(c->p, "true", 4) == 0) { c->p += 4; return true; }
    if (strncmp(c->p, "false", 5) == 0) { c->p += 5; return true; }
    if (strncmp(c->p, "null", 4) == 0) { c->p += 4; return true; }
    return false;
}

static bool json_is_valid(const char *s) {
    if (!s || !s[0]) return false;
    JsonCursor c = { s };
    if (!json_parse_value(&c, 0)) return false;
    json_ws(&c);
    return *c.p == '\0';
}

/* =========================================================================
 * Shared Stage Layout & Helpers
 * ========================================================================= */

static const char *STAGE_ROWS[SH_ROWS] = {
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXErrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
};

static ShGameData *build_sample_gamedata(void) {
    ShGameData *gd = sh_gd_create(16);
    CHECK(gd != NULL);

    /* Vanguard / Guard */
    ShUnitDefEntry e;
    memset(&e, 0, sizeof(e));
    e.def_id = 101;
    strncpy(e.id_str, "op_vanguard_01", SH_UNIT_ID_MAX - 1);
    e.base = (ShUnitBase){
        .max_hp = 2400, .atk = 480, .def = 280, .res = 10, .aspd = 100, .bat = 1.0,
        .block_cnt = 2, .sp_recovery = 1.0, .cost = 12, .respawn_time = 15
    };
    e.profile = (ShAttackProfile){
        .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1,
        .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1
    };
    e.skill = (ShSkill){
        .enabled = true, .auto_cast = true, .sp_type = 0, .sp_cost = 10, .init_sp = 6,
        .duration = 5, .atk_pct_bonus = 0.6, .dmg_type_override = -1
    };
    int32_t r1[] = { 0, 0, 0, 1 };
    memcpy(e.rel_range_rc, r1, sizeof(r1));
    e.rel_range_count = 2;
    e.tier = 3;
    e.pool_copies = 12;
    e.bond_ids[0] = 1; e.bond_ids[1] = 4; e.bond_count = 2;
    CHECK(sh_gd_register_unit(gd, &e) == 101);

    /* Defender */
    memset(&e, 0, sizeof(e));
    e.def_id = 102;
    strncpy(e.id_str, "op_defender_02", SH_UNIT_ID_MAX - 1);
    e.base = (ShUnitBase){
        .max_hp = 3800, .atk = 360, .def = 550, .res = 15, .aspd = 100, .bat = 1.2,
        .block_cnt = 3, .sp_recovery = 1.0, .cost = 18, .respawn_time = 15
    };
    e.profile = (ShAttackProfile){
        .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1,
        .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1
    };
    e.skill = (ShSkill){
        .enabled = true, .auto_cast = true, .sp_type = 0, .sp_cost = 15, .init_sp = 5,
        .duration = 8, .def_pct_bonus = 0.8, .dmg_type_override = -1
    };
    int32_t r2[] = { 0, 0, 0, 1 };
    memcpy(e.rel_range_rc, r2, sizeof(r2));
    e.rel_range_count = 2;
    e.tier = 4;
    e.pool_copies = 9;
    CHECK(sh_gd_register_unit(gd, &e) == 102);

    /* Caster (Arts + Burn element) */
    memset(&e, 0, sizeof(e));
    e.def_id = 103;
    strncpy(e.id_str, "op_caster_03", SH_UNIT_ID_MAX - 1);
    e.base = (ShUnitBase){
        .max_hp = 1600, .atk = 620, .def = 120, .res = 20, .aspd = 100, .bat = 1.4,
        .block_cnt = 1, .sp_recovery = 1.0, .cost = 20, .respawn_time = 15
    };
    e.profile = (ShAttackProfile){
        .dmg_type = SH_DMG_ARTS, .ranged = true, .can_hit_fly = true,
        .max_targets = 2, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0,
        .elem_id = SH_ELEM_BURN, .elem_ratio = 0.45
    };
    e.skill = (ShSkill){
        .enabled = true, .auto_cast = true, .sp_type = 0, .sp_cost = 12, .init_sp = 8,
        .duration = 6, .atk_pct_bonus = 0.5, .dmg_type_override = -1
    };
    int32_t r3[] = { 0, 0, 0, 1, 0, 2, 0, 3, -1, 1, 1, 1, -1, 2, 1, 2 };
    memcpy(e.rel_range_rc, r3, sizeof(r3));
    e.rel_range_count = 8;
    e.tier = 5;
    e.pool_copies = 6;
    CHECK(sh_gd_register_unit(gd, &e) == 103);

    /* Medic */
    memset(&e, 0, sizeof(e));
    e.def_id = 104;
    strncpy(e.id_str, "op_medic_04", SH_UNIT_ID_MAX - 1);
    e.base = (ShUnitBase){
        .max_hp = 1500, .atk = 320, .def = 110, .res = 10, .aspd = 100, .bat = 2.0,
        .block_cnt = 1, .sp_recovery = 1.0, .cost = 16, .respawn_time = 15
    };
    e.profile = (ShAttackProfile){
        .dmg_type = SH_DMG_HEAL, .ranged = true, .is_heal = true,
        .max_targets = 2, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1
    };
    int32_t r4[] = { 0, 0, 0, 1, 0, 2, -1, 0, 1, 0, -1, 1, 1, 1 };
    memcpy(e.rel_range_rc, r4, sizeof(r4));
    e.rel_range_count = 7;
    e.tier = 4;
    e.pool_copies = 9;
    CHECK(sh_gd_register_unit(gd, &e) == 104);

    return gd;
}

static ShWaveTemplate *build_24_enemy_wave(void) {
    ShSpawnEntry entries[24];
    for (int i = 0; i < 24; i++) {
        memset(&entries[i], 0, sizeof(entries[i]));
        entries[i].time = 0.2 + i * 0.55;
        entries[i].player_idx = 0;
        entries[i].def_id = 500 + (i % 4);
        entries[i].x = 10.0;
        entries[i].y = 9.0 + (i % 4);
        entries[i].motion = (i % 6 == 5) ? SH_MOTION_FLY : SH_MOTION_GROUND;
        entries[i].is_boss = (i == 23);
        entries[i].precounted = true;
        entries[i].block_weight = 1;
        entries[i].lpr = (i == 23) ? 2 : 1;
        entries[i].base = (ShUnitBase){
            .max_hp = (i == 23) ? 4200.0 : 1400.0,
            .atk = (i == 23) ? 260.0 : 130.0,
            .def = 80.0, .res = 10.0, .aspd = 100.0, .bat = 1.6,
            .move_speed = 1.05,
            .rank = (i == 23) ? SH_RANK_BOSS : SH_RANK_NORMAL
        };
        entries[i].profile = (ShAttackProfile){
            .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1,
            .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1
        };
        entries[i].route.allow_diagonal = true;
        entries[i].route.leg_count = 1;
        entries[i].route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 9, .c = 2 };
    }
    return sh_wave_template_create(entries, 24);
}

/* =========================================================================
 * Test 1: ShGameData Registry, Hash Rehash & Direct Battle Instantiation
 * ========================================================================= */

static void test_gamedata_registry(void) {
    ShGameData *gd = build_sample_gamedata();
    CHECK(sh_gd_count(gd) == 4);
    CHECK(sh_gd_find_unit(gd, "op_vanguard_01") == 101);
    CHECK(sh_gd_find_unit(gd, "op_defender_02") == 102);
    CHECK(sh_gd_find_unit(gd, "op_caster_03") == 103);
    CHECK(sh_gd_find_unit(gd, "op_medic_04") == 104);
    CHECK(sh_gd_find_unit(gd, "missing_op") == -1);
    CHECK(sh_gd_get_unit(gd, 99999) == NULL);

    /* Bulk-register 100 more auto-assigned units to verify hash table growth */
    for (int i = 0; i < 100; i++) {
        ShUnitDefEntry e;
        memset(&e, 0, sizeof(e));
        e.def_id = -1; /* auto-assign */
        snprintf(e.id_str, sizeof(e.id_str), "unit_auto_%03d", i);
        e.base.max_hp = 1000.0 + i * 10.0;
        e.base.atk = 150.0 + i;
        int32_t id = sh_gd_register_unit(gd, &e);
        CHECK(id > 0);
        CHECK(sh_gd_find_unit(gd, e.id_str) == id);
        const ShUnitDefEntry *got = sh_gd_get_unit(gd, id);
        CHECK(got != NULL && got->base.max_hp == 1000.0 + i * 10.0);
    }
    CHECK(sh_gd_count(gd) == 104);

    /* Idempotent update by id_str */
    ShUnitDefEntry upd = *sh_gd_get_unit(gd, 101);
    upd.base.atk = 500.0;
    CHECK(sh_gd_register_unit(gd, &upd) == 101);
    CHECK(sh_gd_count(gd) == 104);
    CHECK(sh_gd_get_unit(gd, 101)->base.atk == 500.0);

    sh_gd_destroy(gd);
}

/* =========================================================================
 * Test 2: Exact UF Bitflags, ANIM States, Overflow Safety & JSON Escaping
 * ========================================================================= */

static void test_flags_anim_and_overflow(void) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = 77u;
    cfg.has_shared_boss = true;
    cfg.shared_boss_hp = 50000.0;
    cfg.shared_boss_max_hp = 100000.0;

    ShBattle *b = sh_battle_create(&cfg);
    CHECK(b != NULL);
    sh_grid_load_default_rows(sh_battle_grid_mut(b), STAGE_ROWS, SH_ROWS);
    int32_t p0 = sh_battle_add_player(b, 10, 0, false, false);
    int32_t p1 = sh_battle_add_player(b, 20, 0, false, false);
    CHECK(p0 == 0 && p1 == 1);
    b->players[0].dp = 24.9;
    b->players[1].dp = 17.4;

    ShGameData *gd = build_sample_gamedata();
    int32_t s0 = sh_gd_spawn_ally_into_battle(gd, b, 101, p0, SH_KIND_OP, 9, 5, SH_DIR_RIGHT, true);
    int32_t s1 = sh_gd_spawn_ally_into_battle(gd, b, 103, p1, SH_KIND_OP, 10, 4, SH_DIR_RIGHT, false);
    CHECK(s0 >= 0 && s1 >= 0);

    sh_battle_start(b);
    ShUnit *u0 = &b->units[s0];
    ShUnit *u1 = &b->units[s1];

    /* Right after deploy (time == 0), anim should be SH_ANIM_DEPLOY */
    CHECK(sh_wire_unit_anim(b, u0) == SH_ANIM_DEPLOY);

    /* Advance 15 ticks (0.5s > 0.35s) */
    sh_battle_advance(b, 15);
    u0 = &b->units[s0];
    u1 = &b->units[s1];

    /* Exercise every single UF flag bit */
    u0->blocking_count = 1;
    u0->has_stats = true;
    u0->s.flags = SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_STEALTH |
                  SH_FLAG_INVULNERABLE | SH_FLAG_COLD | SH_FLAG_SLEEP;
    u0->s.shield = 250.0;
    u0->motion = SH_MOTION_FLY;
    b->ally_ranges[u0->ally_idx].skill.active = true;

    uint32_t uf = sh_wire_unit_flags(b, u0);
    CHECK((uf & SH_UF_BLOCKED) != 0);
    CHECK((uf & SH_UF_STUNNED) == 0); /* FREEZE/SLEEP suppress redundant STUNNED badge */
    CHECK((uf & SH_UF_FROZEN)  != 0);
    CHECK((uf & SH_UF_STEALTH) != 0);
    CHECK((uf & SH_UF_SKILL)   != 0);
    CHECK((uf & SH_UF_SHIELD)  != 0);
    CHECK((uf & SH_UF_INVULN)  != 0);
    CHECK((uf & SH_UF_COLD)    != 0);
    CHECK((uf & SH_UF_SLEEP)   != 0);
    CHECK((uf & SH_UF_FLYING)  != 0);
    CHECK(uf == (1023u & ~SH_UF_STUNNED));
    CHECK(sh_wire_unit_anim(b, u0) == SH_ANIM_STUN);

    /* Pure STUN (without FREEZE/SLEEP) sets SH_UF_STUNNED */
    u0->s.flags = SH_FLAG_STUN | SH_FLAG_STEALTH | SH_FLAG_INVULNERABLE | SH_FLAG_COLD;
    CHECK((sh_wire_unit_flags(b, u0) & SH_UF_STUNNED) != 0);
    u0->s.flags |= SH_FLAG_FREEZE | SH_FLAG_SLEEP;

    /* Revealed stealth clears SH_UF_STEALTH */
    u0->s.flags |= SH_FLAG_REVEAL;
    CHECK((sh_wire_unit_flags(b, u0) & SH_UF_STEALTH) == 0);

    /* Elemental gauge + downed op optional fields */
    u0->elem[SH_ELEM_BURN] = 375.0;
    u1->alive = false;
    u1->has_body = true;
    u1->death_at = b->time - 0.2;
    u1->respawn_at = b->time + 14.8;
    b->down_op_count = 1;
    CHECK(sh_wire_unit_anim(b, u1) == SH_ANIM_DIE);

    /* Size query (cap == 0) and truncation safety (cap == 32) */
    size_t need = sh_wire_emit_snap(b, "field\"1\\a\n", NULL, 0);
    CHECK(need > 80);

    char tiny[32];
    memset(tiny, 0x5A, sizeof(tiny));
    size_t ret_tiny = sh_wire_emit_snap(b, "field\"1\\a\n", tiny, sizeof(tiny));
    CHECK(ret_tiny == need);
    CHECK(tiny[31] == '\0');

    char *full = (char *)malloc(need + 1);
    CHECK(full != NULL);
    size_t ret_full = sh_wire_emit_snap(b, "field\"1\\a\n", full, need + 1);
    CHECK(ret_full == need);
    CHECK(strlen(full) == need);
    CHECK(json_is_valid(full));
    CHECK(strstr(full, "\"t\":\"b.snap\"") != NULL);
    CHECK(strstr(full, "\"fieldId\":\"field\\\"1\\\\a\\n\"") != NULL);
    CHECK(strstr(full, "\"dp\":24") != NULL);
    CHECK(strstr(full, "\"dps\":{\"10\":24,\"20\":17}") != NULL);
    CHECK(strstr(full, "\"boss\":{\"hp\":50000,\"max\":100000}") != NULL);
    CHECK(strstr(full, "\"down\":[[") != NULL);
    CHECK(strstr(full, "\"elem\":[[") != NULL);
    CHECK(strstr(full, "\"burn\",0.38,0,0]") != NULL);
    free(full);

    sh_battle_destroy(b);
    sh_gd_destroy(gd);
}

/* =========================================================================
 * Test 3: Real 24-Enemy 4-Ally Battle — All 5 Wire Frames + Tracker + Ring
 * ========================================================================= */

static void test_full_24_enemy_4_ally_battle(void) {
    ShGrid shared_grid;
    sh_grid_init(&shared_grid, (ShRect){ 9, 12, 0, 10 });
    sh_grid_load_default_rows(&shared_grid, STAGE_ROWS, SH_ROWS);
    sh_grid_prewarm(&shared_grid);

    ShWaveTemplate *wt = build_24_enemy_wave();
    ShGameData *gd = build_sample_gamedata();

    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = 20261129u;
    cfg.time_limit = 90.0;
    cfg.has_shared_boss = true;
    cfg.shared_boss_hp = 120000.0;
    cfg.shared_boss_max_hp = 120000.0;

    ShBattle *b = sh_battle_create(&cfg);
    sh_battle_attach_shared_grid(b, &shared_grid);
    sh_battle_attach_shared_wave(b, wt);
    int32_t p0 = sh_battle_add_player(b, 0, 0, false, false);

    /* Instantiate 4 allies directly from read-only ShGameData */
    int32_t a0 = sh_gd_spawn_ally_into_battle(gd, b, 101, p0, SH_KIND_OP, 9,  5, SH_DIR_RIGHT, true);
    int32_t a1 = sh_gd_spawn_ally_into_battle(gd, b, 102, p0, SH_KIND_OP, 10, 5, SH_DIR_RIGHT, true);
    int32_t a2 = sh_gd_spawn_ally_into_battle(gd, b, 103, p0, SH_KIND_OP, 11, 4, SH_DIR_RIGHT, false);
    int32_t a3 = sh_gd_spawn_ally_into_battle(gd, b, 104, p0, SH_KIND_OP, 12, 4, SH_DIR_RIGHT, false);
    CHECK(a0 >= 0 && a1 >= 0 && a2 >= 0 && a3 >= 0);

    ShWireTracker tr;
    sh_wire_tracker_init(&tr, 1.0, 10.0, 1000);
    CHECK(tr.snapshot_every == 3);
    CHECK(sh_wire_snapshot_every(2.0, 10.0) == 6);
    CHECK(sh_wire_snapshot_every(1.0, 5.0)  == 6);
    CHECK(sh_wire_snapshot_every(0.5, 10.0) == 3);

    ShEventRing ring;
    sh_ev_ring_init(&ring);

    char buf[65536];
    char sample_snap[16384] = {0};
    char sample_sync[512]   = {0};
    char sample_dmg[4096]   = {0};
    char sample_ev[4096]    = {0};
    char sample_ext[2048]   = {0};

    sh_battle_start(b);
    sh_ev_push_deploy(&ring, b->units[a0].id, b->units[a0].x, b->units[a0].y, SH_DIR_RIGHT);
    sh_ev_push_deploy(&ring, b->units[a1].id, b->units[a1].x, b->units[a1].y, SH_DIR_RIGHT);
    sh_ev_push_spawn(&ring, 5, 500, 10.0, 9.0);
    sh_ev_push_atk(&ring, b->units[a0].id, 5);
    sh_ev_push_dmg(&ring, b->units[a0].id, 5, 427.6, SH_DMG_PHYS);
    sh_ev_push_heal(&ring, b->units[a3].id, b->units[a1].id, 320.0);
    sh_ev_push_skill(&ring, b->units[a0].id, true);
    sh_ev_push_status(&ring, 5, SH_STATUS_COLD, 3.0);
    sh_ev_push_fx(&ring, 2, 5.25, 9.0, 1.5);
    sh_ev_push_die(&ring, 5, b->units[a0].id);
    sh_ev_push_leak(&ring, 6, 1);

    /* Verify b.ev preserves events on too-small buffer and drains on success */
    size_t ev_need = sh_wire_emit_events(&ring, "f-main", 0.5, NULL, 0);
    CHECK(ev_need > 100 && ring.count == 11);
    size_t ev_trunc = sh_wire_emit_events(&ring, "f-main", 0.5, buf, 16);
    CHECK(ev_trunc == ev_need && ring.count == 11);
    size_t ev_len = sh_wire_emit_events(&ring, "f-main", 0.5, sample_ev, sizeof(sample_ev));
    CHECK(ev_len == ev_need && ring.count == 0);
    CHECK(json_is_valid(sample_ev));
    CHECK(strstr(sample_ev, "\"t\":\"b.ev\"") != NULL);
    /* Empty ring returns 0 */
    CHECK(sh_wire_emit_events(&ring, "f-main", 0.5, buf, sizeof(buf)) == 0);

    /* Verify SH_EVENT_RING_CAP (2048) drops oldest half on overflow */
    for (int i = 0; i < 2050; i++) {
        sh_ev_push_atk(&ring, i, i + 1);
    }
    CHECK(ring.dropped == 1024);
    CHECK(ring.count == 1026);
    sh_ev_ring_clear(&ring);

    int snap_count = 0;
    int sync_count = 0;
    int dmg_count  = 0;
    int64_t now_ms = 1000;

    for (int step = 0; step < 3000 && !b->finished; step++) {
        sh_battle_step(b);
        now_ms += 33;

        /* Simulate shared boss HP ticks */
        if (b->tick_count == 30 || b->tick_count == 60 || b->tick_count == 90) {
            b->shared_boss_hp -= 4500.0;
            CHECK(sh_wire_tracker_record_boss(&tr, b));
        }

        if (sh_wire_tracker_should_snap(&tr, b)) {
            size_t n = sh_wire_emit_snap(b, "f-main", buf, sizeof(buf));
            CHECK(n > 0 && n < sizeof(buf));
            CHECK(json_is_valid(buf));
            if (b->tick_count == 180) {
                memcpy(sample_snap, buf, n + 1);
            }
            sh_wire_tracker_mark_snap(&tr, b);
            snap_count++;
        }

        if (sh_wire_tracker_is_sync(&tr, b)) {
            size_t n = sh_wire_emit_sync(b, "battle-42", buf, sizeof(buf));
            CHECK(n > 0 && n < sizeof(buf));
            CHECK(json_is_valid(buf));
            char expect_h[64];
            snprintf(expect_h, sizeof(expect_h), "\"h\":%u", sh_state_hash(b));
            CHECK(strstr(buf, expect_h) != NULL);
            if (!b->finished) {
                CHECK(strstr(buf, "\"done\":true") == NULL);
            }
            sh_wire_tracker_mark_sync(&tr, b);
            sync_count++;
        }

        if (sh_wire_tracker_poll_damage(&tr, now_ms)) {
            size_t n = sh_wire_emit_damage(b, "f-main", "normal", 3, gd, buf, sizeof(buf));
            CHECK(n > 0 && n < sizeof(buf));
            CHECK(json_is_valid(buf));
            if (dmg_count == 3) {
                memcpy(sample_dmg, buf, n + 1);
            }
            dmg_count++;
        }
    }

    CHECK(b->finished);
    CHECK(snap_count > 20);
    CHECK(sync_count >= 5);
    CHECK(dmg_count >= 3);

    /* Final b.sync must carry "done":true and exact state hash */
    size_t sync_n = sh_wire_emit_sync(b, "battle-42", sample_sync, sizeof(sample_sync));
    CHECK(sync_n > 0 && json_is_valid(sample_sync));
    CHECK(strstr(sample_sync, "\"done\":true") != NULL);
    char expect_final_h[64];
    snprintf(expect_final_h, sizeof(expect_final_h), "\"h\":%u", sh_state_hash(b));
    CHECK(strstr(sample_sync, expect_final_h) != NULL);

    /* Final m.damage contains operator string IDs from ShGameData */
    size_t dmg_n = sh_wire_emit_damage(b, "f-main", "boss", 5, gd, sample_dmg, sizeof(sample_dmg));
    CHECK(dmg_n > 0 && json_is_valid(sample_dmg));
    CHECK(strstr(sample_dmg, "\"t\":\"m.damage\"") != NULL);
    CHECK(strstr(sample_dmg, "\"matchId\":\"f-main\"") != NULL);
    CHECK(strstr(sample_dmg, "\"phase\":\"boss\"") != NULL);
    CHECK(strstr(sample_dmg, "\"status\":\"frozen\"") != NULL);
    CHECK(strstr(sample_dmg, "\"available\":true") != NULL);
    CHECK(strstr(sample_dmg, "\"op_vanguard_01\"") != NULL);
    CHECK(strstr(sample_dmg, "\"op_caster_03\"") != NULL);
    CHECK(strstr(sample_dmg, "\"otherDamage\":0") != NULL);

    /* Explicit string playerId / name / seat via sh_wire_emit_match_damage */
    const char *pids[1] = { "p1" };
    const char *pnames[1] = { "Doctor One" };
    int32_t pseats[1] = { 0 };
    size_t mdmg_n = sh_wire_emit_match_damage(b, "m_42", "normal", 1, false,
                                              pids, pnames, pseats, 1, gd,
                                              sample_dmg, sizeof(sample_dmg));
    CHECK(mdmg_n > 0 && json_is_valid(sample_dmg));
    CHECK(strstr(sample_dmg, "\"t\":\"m.damage\"") != NULL);
    CHECK(strstr(sample_dmg, "\"matchId\":\"m_42\"") != NULL);
    CHECK(strstr(sample_dmg, "\"status\":\"live\"") != NULL);
    CHECK(strstr(sample_dmg, "\"playerId\":\"p1\"") != NULL);
    CHECK(strstr(sample_dmg, "\"name\":\"Doctor One\"") != NULL);
    CHECK(strstr(sample_dmg, "\"defId\":\"op_vanguard_01\"") != NULL);

    /* Emit b.ext shared boss HP log */
    size_t ext_n = sh_wire_emit_ext(&tr, "battle-42", sample_ext, sizeof(sample_ext));
    CHECK(ext_n > 0 && json_is_valid(sample_ext));
    CHECK(strstr(sample_ext, "\"bossHp\":[[30,115500],[60,111000],[90,106500]]") != NULL);
    CHECK(sh_wire_emit_ext(&tr, "battle-42", buf, sizeof(buf)) == 0);

    /* Dump sample frames for optional external JSON.parse verification */
    if (getenv("SH_WIRE_DUMP_JSON")) {
        printf("%s\n%s\n%s\n%s\n%s\n", sample_snap, sample_sync, sample_dmg, sample_ev, sample_ext);
    }

    sh_battle_destroy(b);
    sh_wave_template_destroy(wt);
    sh_gd_destroy(gd);
    sh_grid_free(&shared_grid);
}

/* =========================================================================
 * Benchmark: 3,000 Live Battles x sh_wire_emit_snap @ 10 Hz (30,000 snaps/s)
 * ========================================================================= */

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void bench_3000_battles_snap(void) {
    const int N_BATTLES = 3000;
    const int N_SWEEPS  = 10; /* 10 Hz -> 30,000 snapshots */

    ShGrid shared_grid;
    sh_grid_init(&shared_grid, (ShRect){ 9, 12, 0, 10 });
    sh_grid_load_default_rows(&shared_grid, STAGE_ROWS, SH_ROWS);
    sh_grid_prewarm(&shared_grid);

    ShWaveTemplate *wt = build_24_enemy_wave();
    ShGameData *gd = build_sample_gamedata();

    ShBattle **battles = (ShBattle **)malloc((size_t)N_BATTLES * sizeof(ShBattle *));
    CHECK(battles != NULL);

    for (int i = 0; i < N_BATTLES; i++) {
        ShBattleConfig cfg;
        sh_battle_config_default(&cfg);
        cfg.seed = (uint32_t)(1000 + i);
        cfg.time_limit = 90.0;
        ShBattle *b = sh_battle_create(&cfg);
        CHECK(b != NULL);
        sh_battle_attach_shared_grid(b, &shared_grid);
        sh_battle_attach_shared_wave(b, wt);
        sh_battle_reserve(b, 32, 4, 16, 0);
        int32_t p0 = sh_battle_add_player(b, 0, 0, false, false);
        sh_gd_spawn_ally_into_battle(gd, b, 101, p0, SH_KIND_OP, 9,  5, SH_DIR_RIGHT, true);
        sh_gd_spawn_ally_into_battle(gd, b, 102, p0, SH_KIND_OP, 10, 5, SH_DIR_RIGHT, true);
        sh_gd_spawn_ally_into_battle(gd, b, 103, p0, SH_KIND_OP, 11, 4, SH_DIR_RIGHT, false);
        sh_gd_spawn_ally_into_battle(gd, b, 104, p0, SH_KIND_OP, 12, 4, SH_DIR_RIGHT, false);
        sh_battle_start(b);
        /* Advance into active mid-combat wave with many live units */
        sh_battle_advance(b, 150 + (i % 60));
        battles[i] = b;
    }

    char out[16384];
    /* Warmup pass */
    volatile size_t sink = 0;
    for (int i = 0; i < N_BATTLES; i++) {
        sink += sh_wire_emit_snap(battles[i], "f0", out, sizeof(out));
    }

    /* Timed 10 Hz sweep (30,000 live snapshots) */
    uint64_t total_bytes = 0;
    double t0 = now_sec();
    for (int s = 0; s < N_SWEEPS; s++) {
        for (int i = 0; i < N_BATTLES; i++) {
            size_t len = sh_wire_emit_snap(battles[i], "f0", out, sizeof(out));
            total_bytes += (uint64_t)len;
        }
    }
    double elapsed = now_sec() - t0;
    sink += (size_t)total_bytes;
    (void)sink;

    int total_snaps = N_BATTLES * N_SWEEPS;
    double snaps_per_sec = (double)total_snaps / elapsed;
    double mb = (double)total_bytes / (1024.0 * 1024.0);
    double mb_per_sec = mb / elapsed;
    double avg_us = (elapsed * 1e6) / (double)total_snaps;
    double avg_bytes = (double)total_bytes / (double)total_snaps;

    if (!getenv("SH_WIRE_DUMP_JSON")) {
        printf("[bench_wire] 3,000 live battles x 10 Hz (%d snapshots):\n", total_snaps);
        printf("  elapsed:      %.2f ms (%.2f%% of 1,000 ms real-time budget)\n",
               elapsed * 1e3, elapsed * 100.0);
        printf("  throughput:   %.0f snapshots/sec\n", snaps_per_sec);
        printf("  json volume:  %.2f MB (avg %.0f B/snap) -> %.1f MB/sec\n",
               mb, avg_bytes, mb_per_sec);
        printf("  avg latency:  %.3f us/snap (%.0f ns/snap)\n", avg_us, avg_us * 1e3);
    }

    for (int i = 0; i < N_BATTLES; i++) sh_battle_destroy(battles[i]);
    free(battles);
    sh_wave_template_destroy(wt);
    sh_gd_destroy(gd);
    sh_grid_free(&shared_grid);
}

int main(void) {
    test_gamedata_registry();
    test_flags_anim_and_overflow();
    test_full_24_enemy_4_ally_battle();
    bench_3000_battles_snap();
    if (!getenv("SH_WIRE_DUMP_JSON")) {
        printf("[test_wire] ALL %d CHECKS PASSED\n", g_pass);
    }
    return 0;
}
