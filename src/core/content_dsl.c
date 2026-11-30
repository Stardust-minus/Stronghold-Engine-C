/* src/core/content_dsl.c — Zero-JS Plugin DSL Sandbox VM
 * Pure C23 port of server/sim/content/dsl/{validate,bounds,budget,vocab,compile}.js */

#include "stronghold/sh_content.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const uint32_t SH_HOOK_TAG_DSL_MAGIC = 0xD517A601u;

/* =========================================================================
 * Closed Vocabulary Name Tables
 * ========================================================================= */

static const char *const k_trig_names[SH_DSL_TRIG_COUNT] = {
    "battleStart", "deploy", "tick", "attack", "hit", "damaged",
    "heal", "kill", "death", "skillStart", "skillEnd", "statusApplied"
};

static const ShHookEvent k_trig_to_hook[SH_DSL_TRIG_COUNT] = {
    SH_HOOK_BATTLE_START,
    SH_HOOK_DEPLOY,
    SH_HOOK_TICK,
    SH_HOOK_ATTACK,
    SH_HOOK_HIT,
    SH_HOOK_DAMAGED,
    SH_HOOK_HEAL,
    SH_HOOK_KILL,
    SH_HOOK_DEATH,
    SH_HOOK_SKILL_START,
    SH_HOOK_SKILL_END,
    SH_HOOK_STATUS_APPLIED
};

static const char *const k_cond_names[SH_DSL_COND_COUNT] = {
    "hpBelow", "hpAbove", "inSkill", "isBlocked", "chance", "targetKind"
};

static const char *const k_action_names[SH_DSL_ACT_COUNT] = {
    "dealDamage", "heal", "addBuff", "applyStatus", "gainSp", "applyElement",
    "push", "pull", "addShield", "modifyDmg", "setFlag", "addLayer"
};

static const char *const k_target_names[SH_DSL_TGT_COUNT] = {
    "self", "target", "source", "allEnemiesInRange", "nearestEnemy",
    "lowestHpAlly", "allAlliesInRange", "blockedEnemies"
};

static const char *const k_val_op_names[SH_DSL_VAL_COUNT] = {
    "const", "bb", "stat", "mul", "add", "sub", "div", "min", "max", "clamp", "stacks"
};

static int32_t lookup_name(const char *const *table, int32_t count, const char *name) {
    if (!name || !name[0]) return -1;
    for (int32_t i = 0; i < count; i++) {
        if (strcmp(table[i], name) == 0) return i;
    }
    return -1;
}

int32_t sh_dsl_trigger_from_name(const char *name) {
    return lookup_name(k_trig_names, SH_DSL_TRIG_COUNT, name);
}
const char *sh_dsl_trigger_name(ShDslTrigger trig) {
    return ((unsigned int)trig < (unsigned int)SH_DSL_TRIG_COUNT) ? k_trig_names[trig] : "";
}
int32_t sh_dsl_cond_from_name(const char *name) {
    return lookup_name(k_cond_names, SH_DSL_COND_COUNT, name);
}
const char *sh_dsl_cond_name(ShDslCondOp cond) {
    return ((unsigned int)cond < (unsigned int)SH_DSL_COND_COUNT) ? k_cond_names[cond] : "";
}
int32_t sh_dsl_action_from_name(const char *name) {
    return lookup_name(k_action_names, SH_DSL_ACT_COUNT, name);
}
const char *sh_dsl_action_name(ShDslActionOp act) {
    return ((unsigned int)act < (unsigned int)SH_DSL_ACT_COUNT) ? k_action_names[act] : "";
}
int32_t sh_dsl_target_from_name(const char *name) {
    return lookup_name(k_target_names, SH_DSL_TGT_COUNT, name);
}
const char *sh_dsl_target_name(ShDslTargetSel tgt) {
    return ((unsigned int)tgt < (unsigned int)SH_DSL_TGT_COUNT) ? k_target_names[tgt] : "";
}
int32_t sh_dsl_val_op_from_name(const char *name) {
    return lookup_name(k_val_op_names, SH_DSL_VAL_COUNT, name);
}
const char *sh_dsl_val_op_name(ShDslValOp op) {
    return ((unsigned int)op < (unsigned int)SH_DSL_VAL_COUNT) ? k_val_op_names[op] : "";
}

const char *sh_dsl_error_code_name(ShDslErrorCode code) {
    switch (code) {
        case SH_DSL_OK:            return "OK";
        case SH_DSL_ERR_SHAPE:     return "PLUGIN_DSL_SHAPE";
        case SH_DSL_ERR_VERSION:   return "PLUGIN_DSL_VERSION";
        case SH_DSL_ERR_PLUGIN_ID: return "PLUGIN_DSL_PLUGIN_ID";
        case SH_DSL_ERR_BUDGET:    return "PLUGIN_DSL_BUDGET";
        case SH_DSL_ERR_LOOP:      return "PLUGIN_DSL_LOOP";
        case SH_DSL_ERR_TRIGGER:   return "PLUGIN_DSL_TRIGGER";
        case SH_DSL_ERR_CONDITION: return "PLUGIN_DSL_CONDITION";
        case SH_DSL_ERR_ACTION:    return "PLUGIN_DSL_ACTION";
        case SH_DSL_ERR_TARGET:    return "PLUGIN_DSL_TARGET";
        case SH_DSL_ERR_EVERY:     return "PLUGIN_DSL_EVERY";
        case SH_DSL_ERR_NUMBER:    return "PLUGIN_DSL_NUMBER";
        case SH_DSL_ERR_DIV0:      return "PLUGIN_DSL_DIV0";
        case SH_DSL_ERR_VALUE:     return "PLUGIN_DSL_VALUE";
        case SH_DSL_ERR_BOUND:     return "PLUGIN_DATA_BOUND";
        default:                   return "PLUGIN_DSL_UNKNOWN";
    }
}

/* =========================================================================
 * Official Bounds Table & Clamping (bounds.js)
 * ========================================================================= */

double sh_dsl_bound_cap(ShDslBoundKind kind) {
    switch (kind) {
        case SH_DSL_BOUND_ATK_PCT:       return 64.0;
        case SH_DSL_BOUND_ATK_FLAT:      return 100000.0;
        case SH_DSL_BOUND_DEF_PCT:       return 64.0;
        case SH_DSL_BOUND_DEF_FLAT:      return 100000.0;
        case SH_DSL_BOUND_HP_PCT:        return 64.0;
        case SH_DSL_BOUND_HP_FLAT:       return 1000000.0;
        case SH_DSL_BOUND_RES_FLAT:      return 100.0;
        case SH_DSL_BOUND_ASPD:          return 600.0;
        case SH_DSL_BOUND_ATK_SCALE:     return 64.0;
        case SH_DSL_BOUND_SPLASH_RADIUS: return 64.0;
        case SH_DSL_BOUND_MAX_TARGETS:   return 64.0;
        case SH_DSL_BOUND_AMMO:          return 64.0;
        case SH_DSL_BOUND_SP_COST:       return 1000.0;
        case SH_DSL_BOUND_CHARGES:       return 64.0;
        case SH_DSL_BOUND_FORCE:         return 10.0;
        default:                         return INFINITY;
    }
}

double sh_dsl_clamp_bound(ShDslBoundKind kind, double value) {
    if (!isfinite(value)) return 0.0;
    double cap = sh_dsl_bound_cap(kind);
    if (!isfinite(cap)) return value;
    if (fabs(value) <= cap) return value;
    return value < 0.0 ? -cap : cap;
}

static ShDslBoundKind bound_for_buff_mod(bool is_mul, int32_t mod_id) {
    if (is_mul) return SH_DSL_BOUND_ATK_SCALE;
    switch ((ShAddMod)mod_id) {
        case SH_ADD_ATK_FLAT:
        case SH_ADD_ATK_FINAL: return SH_DSL_BOUND_ATK_FLAT;
        case SH_ADD_ATK_PCT:   return SH_DSL_BOUND_ATK_PCT;
        case SH_ADD_DEF_FLAT:  return SH_DSL_BOUND_DEF_FLAT;
        case SH_ADD_DEF_PCT:   return SH_DSL_BOUND_DEF_PCT;
        case SH_ADD_HP_FLAT:   return SH_DSL_BOUND_HP_FLAT;
        case SH_ADD_HP_PCT:    return SH_DSL_BOUND_HP_PCT;
        case SH_ADD_RES_FLAT:  return SH_DSL_BOUND_RES_FLAT;
        case SH_ADD_ASPD:      return SH_DSL_BOUND_ASPD;
        case SH_ADD_MAX_TARGETS: return SH_DSL_BOUND_MAX_TARGETS;
        default:               return SH_DSL_BOUND_ATK_PCT;
    }
}

/* =========================================================================
 * Program Construction Helpers
 * ========================================================================= */

void sh_dsl_program_init(ShDslProgram *prog, const char *plugin_id) {
    if (!prog) return;
    memset(prog, 0, sizeof(*prog));
    prog->dsl_version = SH_DSL_VERSION;
    prog->budget = SH_DSL_DEFAULT_BUDGET;
    if (plugin_id) {
        snprintf(prog->plugin_id, sizeof(prog->plugin_id), "%s", plugin_id);
    }
}

static int16_t alloc_val_node(ShDslProgram *prog) {
    if (!prog || prog->val_count >= SH_DSL_MAX_VAL_NODES) return -1;
    int16_t idx = (int16_t)prog->val_count++;
    ShDslValNode *n = &prog->vals[idx];
    memset(n, 0, sizeof(*n));
    n->a = -1;
    n->b = -1;
    n->c = -1;
    return idx;
}

int16_t sh_dsl_val_const(ShDslProgram *prog, double v) {
    int16_t idx = alloc_val_node(prog);
    if (idx < 0) return -1;
    prog->vals[idx].op = SH_DSL_VAL_CONST;
    prog->vals[idx].const_val = v;
    return idx;
}

int16_t sh_dsl_val_bb(ShDslProgram *prog, const char *key, double fallback) {
    int16_t idx = alloc_val_node(prog);
    if (idx < 0) return -1;
    prog->vals[idx].op = SH_DSL_VAL_BB;
    prog->vals[idx].bb_key = key;
    prog->vals[idx].const_val = fallback;
    return idx;
}

int16_t sh_dsl_val_stat(ShDslProgram *prog, ShDslStatId stat_id, ShDslUnitRef ref) {
    int16_t idx = alloc_val_node(prog);
    if (idx < 0) return -1;
    prog->vals[idx].op = SH_DSL_VAL_STAT;
    prog->vals[idx].stat_id = stat_id;
    prog->vals[idx].unit_ref = ref;
    return idx;
}

int16_t sh_dsl_val_binop(ShDslProgram *prog, ShDslValOp op, int16_t a, int16_t b) {
    int16_t idx = alloc_val_node(prog);
    if (idx < 0) return -1;
    prog->vals[idx].op = op;
    prog->vals[idx].a = a;
    prog->vals[idx].b = b;
    return idx;
}

int16_t sh_dsl_val_clamp(ShDslProgram *prog, int16_t v, int16_t lo, int16_t hi) {
    int16_t idx = alloc_val_node(prog);
    if (idx < 0) return -1;
    prog->vals[idx].op = SH_DSL_VAL_CLAMP;
    prog->vals[idx].a = v;
    prog->vals[idx].b = lo;
    prog->vals[idx].c = hi;
    return idx;
}

int16_t sh_dsl_val_stacks(ShDslProgram *prog, uint32_t key_hash, ShDslUnitRef ref) {
    int16_t idx = alloc_val_node(prog);
    if (idx < 0) return -1;
    prog->vals[idx].op = SH_DSL_VAL_STACKS;
    prog->vals[idx].key_hash = key_hash;
    prog->vals[idx].unit_ref = ref;
    return idx;
}

int16_t sh_dsl_add_action(ShDslProgram *prog, const ShDslAction *act) {
    if (!prog || !act || prog->action_count >= SH_DSL_MAX_ACTIONS) return -1;
    int16_t idx = (int16_t)prog->action_count++;
    prog->actions[idx] = *act;
    return idx;
}

int32_t sh_dsl_add_rule(ShDslProgram *prog, const ShDslRule *rule) {
    if (!prog || !rule || prog->rule_count >= SH_DSL_MAX_RULES) return -1;
    int32_t idx = prog->rule_count++;
    prog->rules[idx] = *rule;
    return idx;
}

/* =========================================================================
 * Validator (validate.js + bounds.js)
 * ========================================================================= */

static bool valid_plugin_id(const char *id) {
    if (!id || !id[0]) return false;
    size_t len = 0;
    for (const char *p = id; *p; p++) {
        char ch = *p;
        bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                  (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        if (!ok) return false;
        len++;
        if (len > 64) return false;
    }
    return len >= 1 && len <= 64;
}

static bool fail_val(ShDslValidationResult *out, ShDslErrorCode code,
                     int32_t rule_idx, int32_t item_idx, const char *msg) {
    if (out) {
        out->ok = false;
        out->code = code;
        out->rule_idx = rule_idx;
        out->item_idx = item_idx;
        snprintf(out->message, sizeof(out->message), "%s: %s",
                 sh_dsl_error_code_name(code), msg ? msg : "invalid");
    }
    return false;
}

static bool validate_val_node(const ShDslProgram *prog, int16_t idx,
                              int32_t depth, int32_t *node_count,
                              uint64_t active_bits[2],
                              bool check_bounds, ShDslBoundKind top_bound,
                              int32_t rule_idx, int32_t item_idx,
                              ShDslValidationResult *out) {
    if (idx < 0 || idx >= prog->val_count) {
        return fail_val(out, SH_DSL_ERR_VALUE, rule_idx, item_idx, "value node index out of range");
    }
    if (depth > SH_DSL_VALUE_CAP) {
        return fail_val(out, SH_DSL_ERR_LOOP, rule_idx, item_idx, "value expression nesting exceeds 64");
    }
    (*node_count)++;
    if (*node_count > SH_DSL_VALUE_CAP) {
        return fail_val(out, SH_DSL_ERR_VALUE, rule_idx, item_idx, "value expression node count exceeds 64");
    }
    int32_t word = idx >> 6;
    uint64_t bit = UINT64_C(1) << (idx & 63);
    if (active_bits[word] & bit) {
        return fail_val(out, SH_DSL_ERR_LOOP, rule_idx, item_idx, "cyclic value expression graph");
    }
    active_bits[word] |= bit;

    const ShDslValNode *n = &prog->vals[idx];
    bool ok = true;
    switch (n->op) {
        case SH_DSL_VAL_CONST:
            if (!isfinite(n->const_val)) {
                ok = fail_val(out, SH_DSL_ERR_NUMBER, rule_idx, item_idx, "non-finite constant");
            } else if (check_bounds && depth == 1 && top_bound != SH_DSL_BOUND_NONE) {
                double cap = sh_dsl_bound_cap(top_bound);
                if (isfinite(cap) && fabs(n->const_val) > cap) {
                    ok = fail_val(out, SH_DSL_ERR_BOUND, rule_idx, item_idx, "literal exceeds official bound cap");
                }
            }
            break;
        case SH_DSL_VAL_BB:
            if (!n->bb_key || !n->bb_key[0]) {
                ok = fail_val(out, SH_DSL_ERR_VALUE, rule_idx, item_idx, "bb requires non-empty key");
            } else if (!isfinite(n->const_val)) {
                ok = fail_val(out, SH_DSL_ERR_NUMBER, rule_idx, item_idx, "bb default must be finite");
            }
            break;
        case SH_DSL_VAL_STAT:
            if ((unsigned int)n->stat_id >= (unsigned int)SH_DSL_STAT_COUNT ||
                (unsigned int)n->unit_ref > (unsigned int)SH_DSL_REF_SOURCE) {
                ok = fail_val(out, SH_DSL_ERR_VALUE, rule_idx, item_idx, "invalid stat id or unit ref");
            }
            break;
        case SH_DSL_VAL_STACKS:
            if ((unsigned int)n->unit_ref > (unsigned int)SH_DSL_REF_SOURCE) {
                ok = fail_val(out, SH_DSL_ERR_VALUE, rule_idx, item_idx, "invalid stacks unit ref");
            }
            break;
        case SH_DSL_VAL_MUL:
        case SH_DSL_VAL_ADD:
        case SH_DSL_VAL_SUB:
        case SH_DSL_VAL_DIV:
        case SH_DSL_VAL_MIN:
        case SH_DSL_VAL_MAX:
            if (n->op == SH_DSL_VAL_DIV && n->b >= 0 && n->b < prog->val_count) {
                const ShDslValNode *rhs = &prog->vals[n->b];
                if (rhs->op == SH_DSL_VAL_CONST && rhs->const_val == 0.0) {
                    ok = fail_val(out, SH_DSL_ERR_DIV0, rule_idx, item_idx, "division by literal zero");
                    break;
                }
            }
            ok = validate_val_node(prog, n->a, depth + 1, node_count, active_bits, false, SH_DSL_BOUND_NONE, rule_idx, item_idx, out) &&
                 validate_val_node(prog, n->b, depth + 1, node_count, active_bits, false, SH_DSL_BOUND_NONE, rule_idx, item_idx, out);
            break;
        case SH_DSL_VAL_CLAMP:
            ok = validate_val_node(prog, n->a, depth + 1, node_count, active_bits, false, SH_DSL_BOUND_NONE, rule_idx, item_idx, out) &&
                 validate_val_node(prog, n->b, depth + 1, node_count, active_bits, false, SH_DSL_BOUND_NONE, rule_idx, item_idx, out) &&
                 validate_val_node(prog, n->c, depth + 1, node_count, active_bits, false, SH_DSL_BOUND_NONE, rule_idx, item_idx, out);
            break;
        default:
            ok = fail_val(out, SH_DSL_ERR_VALUE, rule_idx, item_idx, "unknown value op");
            break;
    }

    active_bits[word] &= ~bit;
    return ok;
}

static bool validate_val_root(const ShDslProgram *prog, int16_t idx,
                              bool check_bounds, ShDslBoundKind bound,
                              int32_t rule_idx, int32_t item_idx,
                              ShDslValidationResult *out) {
    int32_t node_count = 0;
    uint64_t active_bits[2] = { 0u, 0u };
    return validate_val_node(prog, idx, 1, &node_count, active_bits, check_bounds, bound, rule_idx, item_idx, out);
}

static bool validate_action_range(const ShDslProgram *prog, int16_t start, int16_t count,
                                  int32_t depth, uint64_t active_actions,
                                  bool check_bounds, int32_t rule_idx,
                                  ShDslValidationResult *out) {
    if (count == 0) return true;
    if (depth > SH_DSL_MAX_THEN_DEPTH) {
        return fail_val(out, SH_DSL_ERR_LOOP, rule_idx, start, "then nesting exceeds depth 4");
    }
    if (start < 0 || count < 0 || start + count > prog->action_count) {
        return fail_val(out, SH_DSL_ERR_ACTION, rule_idx, start, "action slice out of bounds");
    }

    for (int32_t i = start; i < start + count; i++) {
        uint64_t bit = UINT64_C(1) << (unsigned int)i;
        if (active_actions & bit) {
            return fail_val(out, SH_DSL_ERR_LOOP, rule_idx, i, "cyclic then action chain");
        }
        const ShDslAction *a = &prog->actions[i];
        if ((unsigned int)a->op >= (unsigned int)SH_DSL_ACT_COUNT) {
            return fail_val(out, SH_DSL_ERR_ACTION, rule_idx, i, "unknown action op");
        }
        if ((unsigned int)a->target >= (unsigned int)SH_DSL_TGT_COUNT) {
            return fail_val(out, SH_DSL_ERR_TARGET, rule_idx, i, "unknown target selector");
        }
        if (!isfinite(a->target_radius) || a->target_radius < 0.0) {
            return fail_val(out, SH_DSL_ERR_NUMBER, rule_idx, i, "invalid target_radius");
        }

        switch (a->op) {
            case SH_DSL_ACT_DEAL_DAMAGE:
                if (a->times < 0 || a->times > SH_DSL_TIMES_MAX) {
                    return fail_val(out, SH_DSL_ERR_NUMBER, rule_idx, i, "damage times must be 1..8");
                }
                if ((unsigned int)a->dmg_type > (unsigned int)SH_DMG_HEAL) {
                    return fail_val(out, SH_DSL_ERR_ACTION, rule_idx, i, "invalid damage type");
                }
                if (!validate_val_root(prog, a->amount_val, check_bounds, SH_DSL_BOUND_NONE, rule_idx, i, out)) return false;
                if (a->extra_val >= 0 && !validate_val_root(prog, a->extra_val, false, SH_DSL_BOUND_NONE, rule_idx, i, out)) return false;
                break;
            case SH_DSL_ACT_HEAL:
            case SH_DSL_ACT_GAIN_SP:
            case SH_DSL_ACT_MODIFY_DMG:
            case SH_DSL_ACT_ADD_LAYER:
                if (!validate_val_root(prog, a->amount_val, check_bounds, SH_DSL_BOUND_NONE, rule_idx, i, out)) return false;
                break;
            case SH_DSL_ACT_ADD_SHIELD:
                if (!validate_val_root(prog, a->amount_val, check_bounds, SH_DSL_BOUND_NONE, rule_idx, i, out)) return false;
                if (a->duration_val >= 0 && !validate_val_root(prog, a->duration_val, false, SH_DSL_BOUND_NONE, rule_idx, i, out)) return false;
                break;
            case SH_DSL_ACT_PUSH:
            case SH_DSL_ACT_PULL:
                if (!validate_val_root(prog, a->amount_val, check_bounds, SH_DSL_BOUND_FORCE, rule_idx, i, out)) return false;
                break;
            case SH_DSL_ACT_APPLY_STATUS:
                if (a->status_id == SH_STATUS_NONE || (unsigned int)a->status_id >= (unsigned int)SH_STATUS_COUNT) {
                    return fail_val(out, SH_DSL_ERR_ACTION, rule_idx, i, "applyStatus requires valid status_id");
                }
                if (!validate_val_root(prog, a->duration_val, false, SH_DSL_BOUND_NONE, rule_idx, i, out)) return false;
                if (a->extra_val >= 0 && !validate_val_root(prog, a->extra_val, false, SH_DSL_BOUND_NONE, rule_idx, i, out)) return false;
                break;
            case SH_DSL_ACT_APPLY_ELEMENT:
                if ((unsigned int)a->elem_id >= (unsigned int)SH_ELEM_COUNT) {
                    return fail_val(out, SH_DSL_ERR_ACTION, rule_idx, i, "applyElement requires valid elem_id");
                }
                if (!validate_val_root(prog, a->amount_val, false, SH_DSL_BOUND_NONE, rule_idx, i, out)) return false;
                break;
            case SH_DSL_ACT_ADD_BUFF:
                if (a->mod_count < 0 || a->mod_count > SH_DSL_MAX_BUFF_MODS) {
                    return fail_val(out, SH_DSL_ERR_ACTION, rule_idx, i, "invalid buff mod count");
                }
                if (a->duration_val >= 0 && !validate_val_root(prog, a->duration_val, false, SH_DSL_BOUND_NONE, rule_idx, i, out)) return false;
                for (int32_t m = 0; m < a->mod_count; m++) {
                    const ShDslBuffModSpec *ms = &a->mods[m];
                    if (ms->is_mul) {
                        if (ms->mod_id < 0 || ms->mod_id >= SH_MUL_COUNT) {
                            return fail_val(out, SH_DSL_ERR_ACTION, rule_idx, i, "invalid mul mod id");
                        }
                    } else {
                        if (ms->mod_id < 0 || ms->mod_id >= SH_ADD_COUNT) {
                            return fail_val(out, SH_DSL_ERR_ACTION, rule_idx, i, "invalid add mod id");
                        }
                    }
                    ShDslBoundKind bk = bound_for_buff_mod(ms->is_mul, ms->mod_id);
                    if (!validate_val_root(prog, ms->val_idx, check_bounds, bk, rule_idx, i, out)) return false;
                }
                break;
            case SH_DSL_ACT_SET_FLAG:
                if (a->flag_bits == 0u) {
                    return fail_val(out, SH_DSL_ERR_ACTION, rule_idx, i, "setFlag requires non-zero flag_bits");
                }
                if (a->duration_val >= 0 && !validate_val_root(prog, a->duration_val, false, SH_DSL_BOUND_NONE, rule_idx, i, out)) return false;
                break;
            default:
                return fail_val(out, SH_DSL_ERR_ACTION, rule_idx, i, "unknown action op");
        }

        if (a->then_count > 0) {
            if (!validate_action_range(prog, a->then_start, a->then_count, depth + 1,
                                       active_actions | bit, check_bounds, rule_idx, out)) {
                return false;
            }
        } else if (a->then_count < 0) {
            return fail_val(out, SH_DSL_ERR_ACTION, rule_idx, i, "negative then_count");
        }
    }
    return true;
}

bool sh_dsl_validate(const ShDslProgram *prog, bool check_bounds, ShDslValidationResult *out) {
    if (out) {
        memset(out, 0, sizeof(*out));
        out->ok = true;
        out->code = SH_DSL_OK;
        out->rule_idx = -1;
        out->item_idx = -1;
    }
    if (!prog) return fail_val(out, SH_DSL_ERR_SHAPE, -1, -1, "null DSL program");
    if (prog->dsl_version != SH_DSL_VERSION) {
        return fail_val(out, SH_DSL_ERR_VERSION, -1, -1, "only dsl version 1 is accepted");
    }
    if (!valid_plugin_id(prog->plugin_id)) {
        return fail_val(out, SH_DSL_ERR_PLUGIN_ID, -1, -1, "plugin_id must match [A-Za-z0-9_-]{1,64}");
    }
    if (prog->budget < 0 || prog->budget > SH_DSL_BUDGET_MAX) {
        return fail_val(out, SH_DSL_ERR_BUDGET, -1, -1, "budget must be 0 (default) or 1..10000000");
    }
    if (prog->rule_count < 0 || prog->rule_count > SH_DSL_MAX_RULES ||
        prog->action_count < 0 || prog->action_count > SH_DSL_MAX_ACTIONS ||
        prog->val_count < 0 || prog->val_count > SH_DSL_MAX_VAL_NODES) {
        return fail_val(out, SH_DSL_ERR_SHAPE, -1, -1, "program table count out of bounds");
    }

    for (int32_t r = 0; r < prog->rule_count; r++) {
        const ShDslRule *rule = &prog->rules[r];
        if ((unsigned int)rule->trigger >= (unsigned int)SH_DSL_TRIG_COUNT) {
            return fail_val(out, SH_DSL_ERR_TRIGGER, r, -1, "unknown trigger");
        }
        if (!isfinite(rule->cooldown) || rule->cooldown < 0.0) {
            return fail_val(out, SH_DSL_ERR_NUMBER, r, -1, "cooldown must be finite and >= 0");
        }
        if (!isfinite(rule->interval) || rule->interval < 0.0) {
            return fail_val(out, SH_DSL_ERR_EVERY, r, -1, "interval must be finite and >= 0");
        }
        if (rule->interval > 0.0 && rule->interval < SH_TICK - 1e-12) {
            return fail_val(out, SH_DSL_ERR_EVERY, r, -1, "tick interval must be >= 1/30 s");
        }
        if (rule->cond_count < 0 || rule->cond_count > SH_DSL_MAX_CONDS_PER_RULE) {
            return fail_val(out, SH_DSL_ERR_CONDITION, r, -1, "invalid condition count");
        }

        for (int32_t c = 0; c < rule->cond_count; c++) {
            const ShDslCond *cond = &rule->conds[c];
            if ((unsigned int)cond->op >= (unsigned int)SH_DSL_COND_COUNT) {
                return fail_val(out, SH_DSL_ERR_CONDITION, r, c, "unknown condition op");
            }
            if ((unsigned int)cond->subject > (unsigned int)SH_DSL_REF_SOURCE) {
                return fail_val(out, SH_DSL_ERR_CONDITION, r, c, "invalid condition subject");
            }
            if (cond->op == SH_DSL_COND_HP_BELOW || cond->op == SH_DSL_COND_HP_ABOVE || cond->op == SH_DSL_COND_CHANCE) {
                if (!validate_val_root(prog, cond->val_idx, false, SH_DSL_BOUND_NONE, r, c, out)) return false;
                const ShDslValNode *vn = &prog->vals[cond->val_idx];
                if (vn->op == SH_DSL_VAL_CONST) {
                    if (cond->op == SH_DSL_COND_HP_BELOW && (vn->const_val <= 0.0 || vn->const_val > 1.0)) {
                        return fail_val(out, SH_DSL_ERR_NUMBER, r, c, "hpBelow threshold must be in (0, 1]");
                    }
                    if (cond->op == SH_DSL_COND_HP_ABOVE && (vn->const_val < 0.0 || vn->const_val >= 1.0)) {
                        return fail_val(out, SH_DSL_ERR_NUMBER, r, c, "hpAbove threshold must be in [0, 1)");
                    }
                    if (cond->op == SH_DSL_COND_CHANCE && (vn->const_val < 0.0 || vn->const_val > 1.0)) {
                        return fail_val(out, SH_DSL_ERR_NUMBER, r, c, "chance probability must be in [0, 1]");
                    }
                }
            } else if (cond->op == SH_DSL_COND_TARGET_KIND) {
                if ((unsigned int)cond->expected_kind > (unsigned int)SH_KIND_DEVICE) {
                    return fail_val(out, SH_DSL_ERR_CONDITION, r, c, "invalid targetKind");
                }
            }
        }

        if (!validate_action_range(prog, rule->action_start, rule->action_count, 0, 0u, check_bounds, r, out)) {
            return false;
        }
    }

    return true;
}

bool sh_dsl_compile(const ShDslProgram *src, const ShBlackboard *bb,
                    ShDslCompiled *out, ShDslValidationResult *out_err) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!sh_dsl_validate(src, true, out_err)) {
        return false;
    }
    out->program = *src;
    if (out->program.budget == 0) out->program.budget = SH_DSL_DEFAULT_BUDGET;
    if (bb) out->bb = *bb;
    else sh_bb_init(&out->bb);
    out->valid = true;
    return true;
}

/* =========================================================================
 * Runtime Evaluation, Target Selection, Budget & Re-Entrancy Guard
 * ========================================================================= */

static inline bool valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static ShUnit *unit_for_ref(ShDslRuntime *rt, ShDslUnitRef ref, int32_t target_slot, int32_t source_slot) {
    if (!rt || !rt->battle) return NULL;
    int32_t slot = rt->unit_slot;
    if (ref == SH_DSL_REF_TARGET) slot = target_slot;
    else if (ref == SH_DSL_REF_SOURCE) slot = source_slot;
    return valid_slot(rt->battle, slot) ? &rt->battle->units[slot] : NULL;
}

int32_t sh_dsl_get_layers(const ShDslRuntime *rt, uint32_t key_hash) {
    if (!rt) return 0;
    for (int32_t i = 0; i < rt->layer_count; i++) {
        if (rt->layers[i].key_hash == key_hash) return rt->layers[i].count;
    }
    return 0;
}

static void add_layer_count(ShDslRuntime *rt, uint32_t key_hash, int32_t delta) {
    if (!rt || delta == 0) return;
    for (int32_t i = 0; i < rt->layer_count; i++) {
        if (rt->layers[i].key_hash == key_hash) {
            rt->layers[i].count += delta;
            if (rt->layers[i].count < 0) rt->layers[i].count = 0;
            return;
        }
    }
    if (rt->layer_count < SH_DSL_MAX_LAYERS && delta > 0) {
        rt->layers[rt->layer_count].key_hash = key_hash;
        rt->layers[rt->layer_count].count = delta;
        rt->layer_count++;
    }
}

static void track_plugin_buff_key(ShDslRuntime *rt, uint32_t key_hash) {
    if (!rt || key_hash == 0u) return;
    for (int32_t i = 0; i < rt->tracked_buff_count; i++) {
        if (rt->tracked_buff_keys[i] == key_hash) return;
    }
    if (rt->tracked_buff_count < SH_DSL_MAX_TRACKED_BUFFS) {
        rt->tracked_buff_keys[rt->tracked_buff_count++] = key_hash;
    }
}

static void dsl_budget_cutoff(ShDslRuntime *rt) {
    if (!rt || rt->budget_disabled) return;
    rt->budget_disabled = true;

    /* Strip all buffs applied by this plugin from every unit in battle (budget.js stripBuffs) */
    if (rt->battle && rt->tracked_buff_count > 0) {
        ShBattle *b = rt->battle;
        for (int32_t u = 0; u < b->unit_count; u++) {
            ShUnit *unit = &b->units[u];
            if (unit->buff_count <= 0) continue;
            for (int32_t k = 0; k < rt->tracked_buff_count; k++) {
                int32_t bidx = sh_unit_find_buff(b, unit, rt->tracked_buff_keys[k]);
                if (bidx >= 0) sh_unit_remove_buff_idx(b, unit, bidx);
            }
        }
    }

    /* Detach hooks immediately so exhausted plugin consumes zero further CPU */
    if (rt->bus) {
        for (int32_t t = 0; t < SH_DSL_TRIG_COUNT; t++) {
            if (rt->hook_handles[t] != 0u) {
                sh_hooks_off(rt->bus, rt->hook_handles[t]);
                rt->hook_handles[t] = 0u;
            }
        }
    }
}

static bool charge_budget(ShDslRuntime *rt) {
    if (!rt || rt->budget_disabled) return false;
    if (rt->budget_used >= rt->budget_limit) {
        dsl_budget_cutoff(rt);
        return false;
    }
    rt->budget_used++;
    return true;
}

static double eval_val_rec(ShDslRuntime *rt, int16_t idx, int32_t depth, int32_t *nodes,
                           int32_t target_slot, int32_t source_slot) {
    if (!rt || !rt->compiled || rt->budget_disabled) return 0.0;
    const ShDslProgram *prog = &rt->compiled->program;
    if (idx < 0 || idx >= prog->val_count) return 0.0;
    if (depth > SH_DSL_VALUE_CAP) return 0.0;
    (*nodes)++;
    if (*nodes > SH_DSL_VALUE_CAP) return 0.0;

    const ShDslValNode *n = &prog->vals[idx];
    double res = 0.0;
    switch (n->op) {
        case SH_DSL_VAL_CONST:
            res = n->const_val;
            break;
        case SH_DSL_VAL_BB:
            res = sh_bb_get_or(&rt->compiled->bb, n->bb_key, n->const_val);
            break;
        case SH_DSL_VAL_STAT: {
            ShUnit *u = unit_for_ref(rt, n->unit_ref, target_slot, source_slot);
            if (!u || !rt->battle) return 0.0;
            const ShUnitStats *s = sh_unit_stats_fast(rt->battle, u);
            switch (n->stat_id) {
                case SH_DSL_STAT_ATK:      res = s->atk; break;
                case SH_DSL_STAT_MAX_HP:   res = s->max_hp; break;
                case SH_DSL_STAT_HP:       res = u->hp; break;
                case SH_DSL_STAT_DEF:      res = s->def; break;
                case SH_DSL_STAT_RES:      res = s->res; break;
                case SH_DSL_STAT_ASPD:     res = s->aspd; break;
                case SH_DSL_STAT_HP_RATIO: res = (s->max_hp > 0.0) ? (u->hp / s->max_hp) : 0.0; break;
                default:                   res = 0.0; break;
            }
            break;
        }
        case SH_DSL_VAL_STACKS: {
            ShUnit *u = unit_for_ref(rt, n->unit_ref, target_slot, source_slot);
            int32_t st = 0;
            if (u && rt->battle && n->key_hash != 0u) {
                int32_t bidx = sh_unit_find_buff(rt->battle, u, n->key_hash);
                if (bidx >= 0) st = rt->battle->buff_pool[u->buff_ids[bidx]].stacks;
            }
            if (st == 0 && n->key_hash != 0u) {
                st = sh_dsl_get_layers(rt, n->key_hash);
            }
            res = (double)st;
            break;
        }
        case SH_DSL_VAL_MUL: {
            double a = eval_val_rec(rt, n->a, depth + 1, nodes, target_slot, source_slot);
            double b = eval_val_rec(rt, n->b, depth + 1, nodes, target_slot, source_slot);
            res = a * b;
            break;
        }
        case SH_DSL_VAL_ADD: {
            double a = eval_val_rec(rt, n->a, depth + 1, nodes, target_slot, source_slot);
            double b = eval_val_rec(rt, n->b, depth + 1, nodes, target_slot, source_slot);
            res = a + b;
            break;
        }
        case SH_DSL_VAL_SUB: {
            double a = eval_val_rec(rt, n->a, depth + 1, nodes, target_slot, source_slot);
            double b = eval_val_rec(rt, n->b, depth + 1, nodes, target_slot, source_slot);
            res = a - b;
            break;
        }
        case SH_DSL_VAL_DIV: {
            double a = eval_val_rec(rt, n->a, depth + 1, nodes, target_slot, source_slot);
            double b = eval_val_rec(rt, n->b, depth + 1, nodes, target_slot, source_slot);
            res = (!isfinite(b) || b == 0.0) ? 0.0 : (a / b);
            break;
        }
        case SH_DSL_VAL_MIN: {
            double a = eval_val_rec(rt, n->a, depth + 1, nodes, target_slot, source_slot);
            double b = eval_val_rec(rt, n->b, depth + 1, nodes, target_slot, source_slot);
            res = a < b ? a : b;
            break;
        }
        case SH_DSL_VAL_MAX: {
            double a = eval_val_rec(rt, n->a, depth + 1, nodes, target_slot, source_slot);
            double b = eval_val_rec(rt, n->b, depth + 1, nodes, target_slot, source_slot);
            res = a > b ? a : b;
            break;
        }
        case SH_DSL_VAL_CLAMP: {
            double v = eval_val_rec(rt, n->a, depth + 1, nodes, target_slot, source_slot);
            double lo = eval_val_rec(rt, n->b, depth + 1, nodes, target_slot, source_slot);
            double hi = eval_val_rec(rt, n->c, depth + 1, nodes, target_slot, source_slot);
            if (lo > hi) { double tmp = lo; lo = hi; hi = tmp; }
            res = v < lo ? lo : (v > hi ? hi : v);
            break;
        }
        default:
            res = 0.0;
            break;
    }
    return isfinite(res) ? res : 0.0;
}

double sh_dsl_eval_value(ShDslRuntime *rt, int16_t val_idx, int32_t target_slot, int32_t source_slot) {
    if (!rt || !rt->compiled || rt->budget_disabled) return 0.0;
    rt->evals_executed++;
    int32_t nodes = 0;
    return eval_val_rec(rt, val_idx, 1, &nodes, target_slot, source_slot);
}

static bool eval_single_cond(ShDslRuntime *rt, const ShDslCond *c, int32_t target_slot, int32_t source_slot) {
    ShBattle *b = rt->battle;
    bool result = false;

    switch (c->op) {
        case SH_DSL_COND_HP_BELOW: {
            ShUnit *u = unit_for_ref(rt, c->subject, target_slot, source_slot);
            double thr = sh_dsl_eval_value(rt, c->val_idx, target_slot, source_slot);
            if (u) {
                const ShUnitStats *s = sh_unit_stats_fast(b, u);
                double ratio = (s->max_hp > 0.0) ? (u->hp / s->max_hp) : 0.0;
                result = (ratio < thr);
            }
            break;
        }
        case SH_DSL_COND_HP_ABOVE: {
            ShUnit *u = unit_for_ref(rt, c->subject, target_slot, source_slot);
            double thr = sh_dsl_eval_value(rt, c->val_idx, target_slot, source_slot);
            if (u) {
                const ShUnitStats *s = sh_unit_stats_fast(b, u);
                double ratio = (s->max_hp > 0.0) ? (u->hp / s->max_hp) : 0.0;
                result = (ratio > thr);
            }
            break;
        }
        case SH_DSL_COND_IN_SKILL: {
            ShUnit *u = unit_for_ref(rt, c->subject, target_slot, source_slot);
            if (u) {
                if (rt->skill_rt && u->slot == rt->unit_slot && rt->skill_rt->active) {
                    result = true;
                } else if (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].skill.active) {
                    result = true;
                }
            }
            break;
        }
        case SH_DSL_COND_IS_BLOCKED: {
            ShUnit *u = unit_for_ref(rt, c->subject, target_slot, source_slot);
            if (u) {
                result = (u->side == SH_SIDE_ENEMY) ? (u->blocked_by >= 0) : (u->blocking_count > 0);
            }
            break;
        }
        case SH_DSL_COND_CHANCE: {
            double p = sh_dsl_eval_value(rt, c->val_idx, target_slot, source_slot);
            result = sh_rng_chance(&b->rng, p);
            break;
        }
        case SH_DSL_COND_TARGET_KIND: {
            ShUnit *t = valid_slot(b, target_slot) ? &b->units[target_slot] : NULL;
            result = (t != NULL && (ShUnitKind)t->kind == c->expected_kind);
            break;
        }
        default:
            result = false;
            break;
    }
    return c->negate ? !result : result;
}

static bool eval_rule_conds(ShDslRuntime *rt, const ShDslRule *rule, int32_t target_slot, int32_t source_slot) {
    /* Evaluate structural conditions first, chance last (so failed checks never draw RNG) */
    for (int32_t i = 0; i < rule->cond_count; i++) {
        if (rule->conds[i].op == SH_DSL_COND_CHANCE) continue;
        if (!eval_single_cond(rt, &rule->conds[i], target_slot, source_slot)) return false;
    }
    for (int32_t i = 0; i < rule->cond_count; i++) {
        if (rule->conds[i].op != SH_DSL_COND_CHANCE) continue;
        if (!eval_single_cond(rt, &rule->conds[i], target_slot, source_slot)) return false;
    }
    return true;
}

static bool in_owner_range_key(const ShBattle *b, const ShUnit *owner, int32_t r, int32_t c) {
    if (!owner || owner->ally_idx < 0 || !b->ally_ranges) return false;
    if (!sh_grid_in_bounds(r, c)) return false;
    const ShAllyRange *ar = &b->ally_ranges[owner->ally_idx];
    if (ar->range_key_count <= 0) return false;
    int32_t k = r * SH_COLS + c;
    return (ar->range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
}

static int32_t resolve_targets(ShDslRuntime *rt, const ShDslAction *a,
                               int32_t cur_target, int32_t cur_source,
                               int32_t *out_slots, int32_t max_slots) {
    ShBattle *b = rt->battle;
    ShUnit *owner = valid_slot(b, rt->unit_slot) ? &b->units[rt->unit_slot] : NULL;
    int32_t n = 0;

    switch (a->target) {
        case SH_DSL_TGT_SELF:
            if (owner && n < max_slots) out_slots[n++] = owner->slot;
            break;
        case SH_DSL_TGT_TARGET:
            if (valid_slot(b, cur_target) && n < max_slots) out_slots[n++] = cur_target;
            break;
        case SH_DSL_TGT_SOURCE:
            if (valid_slot(b, cur_source) && n < max_slots) out_slots[n++] = cur_source;
            break;
        case SH_DSL_TGT_ALL_ENEMIES_IN_RANGE:
            if (!owner) break;
            for (int32_t i = 0; i < b->enemy_count && n < max_slots; i++) {
                int32_t eslot = b->enemy_slots[i];
                ShUnit *e = &b->units[eslot];
                if (!e->alive || e->hidden || e->kind == SH_KIND_DEVICE) continue;
                const ShUnitStats *es = sh_unit_stats_fast(b, e);
                if (es->flags & SH_FLAG_UNTARGETABLE) continue;
                int32_t er = sh_js_round_i32(e->y), ec = sh_js_round_i32(e->x);
                bool hit = false;
                if (a->target_radius > 0.0) {
                    hit = sh_hypot(e->x - owner->x, e->y - owner->y) <= a->target_radius + 1e-9;
                } else {
                    hit = in_owner_range_key(b, owner, er, ec);
                }
                if (hit) out_slots[n++] = eslot;
            }
            break;
        case SH_DSL_TGT_NEAREST_ENEMY: {
            if (!owner) break;
            int32_t best = -1;
            double best_d = INFINITY;
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t eslot = b->enemy_slots[i];
                ShUnit *e = &b->units[eslot];
                if (!e->alive || e->hidden || e->kind == SH_KIND_DEVICE) continue;
                const ShUnitStats *es = sh_unit_stats_fast(b, e);
                if (es->flags & SH_FLAG_UNTARGETABLE) continue;
                double d = sh_hypot(e->x - owner->x, e->y - owner->y);
                if (a->target_radius > 0.0 && d > a->target_radius + 1e-9) continue;
                if (d < best_d) {
                    best_d = d;
                    best = eslot;
                }
            }
            if (best >= 0 && n < max_slots) out_slots[n++] = best;
            break;
        }
        case SH_DSL_TGT_LOWEST_HP_ALLY: {
            if (!owner) break;
            int32_t best = -1;
            double best_ratio = 2.0;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t aslot = b->ally_slots[i];
                ShUnit *al = &b->units[aslot];
                if (!al->alive || !al->deployed || al->kind == SH_KIND_DEVICE) continue;
                if (owner->player_idx >= 0 && al->player_idx != owner->player_idx) continue;
                const ShUnitStats *as = sh_unit_stats_fast(b, al);
                if (as->max_hp <= 0.0 || al->hp >= as->max_hp - 1e-9) continue;
                double ratio = al->hp / as->max_hp;
                if (ratio < best_ratio - 1e-9) {
                    best_ratio = ratio;
                    best = aslot;
                }
            }
            if (best >= 0 && n < max_slots) out_slots[n++] = best;
            break;
        }
        case SH_DSL_TGT_ALL_ALLIES_IN_RANGE:
            if (!owner) break;
            for (int32_t i = 0; i < b->ally_count && n < max_slots; i++) {
                int32_t aslot = b->ally_slots[i];
                ShUnit *al = &b->units[aslot];
                if (!al->alive || !al->deployed || al->kind == SH_KIND_DEVICE) continue;
                bool hit = (a->target_radius > 0.0)
                    ? (sh_hypot(al->x - owner->x, al->y - owner->y) <= a->target_radius + 1e-9)
                    : in_owner_range_key(b, owner, al->tile_r, al->tile_c);
                if (hit) out_slots[n++] = aslot;
            }
            break;
        case SH_DSL_TGT_BLOCKED_ENEMIES:
            if (!owner || owner->ally_idx < 0 || !b->ally_ranges) break;
            {
                const ShAllyRange *ar = &b->ally_ranges[owner->ally_idx];
                for (int32_t i = 0; i < owner->blocking_count && i < SH_MAX_BLOCKING && n < max_slots; i++) {
                    int32_t eslot = ar->blocking[i];
                    if (valid_slot(b, eslot) && b->units[eslot].alive) {
                        out_slots[n++] = eslot;
                    }
                }
            }
            break;
        default:
            break;
    }
    return n;
}

static bool run_action_slice(ShDslRuntime *rt, int16_t start, int16_t count, int32_t depth,
                             ShHookCtx *hook_ctx, int32_t target_slot, int32_t source_slot);

static void execute_action_on_target(ShDslRuntime *rt, const ShDslAction *a,
                                     ShHookCtx *hook_ctx, int32_t tslot, int32_t source_slot) {
    ShBattle *b = rt->battle;
    if (!valid_slot(b, tslot)) return;
    ShUnit *tgt = &b->units[tslot];
    int32_t src_slot = rt->unit_slot;

    switch (a->op) {
        case SH_DSL_ACT_DEAL_DAMAGE: {
            double amt = sh_dsl_eval_value(rt, a->amount_val, tslot, source_slot);
            if (!(amt > 0.0) || !isfinite(amt)) break;
            if (a->lose_hp) {
                if (a->extra_val >= 0) {
                    double min_rem = sh_dsl_eval_value(rt, a->extra_val, tslot, source_slot);
                    if (tgt->hp - amt < min_rem) break;
                }
                sh_deal_hp_lose(b, src_slot, tslot, amt);
                break;
            }
            int32_t times = a->times > 0 ? a->times : 1;
            if (times > SH_DSL_TIMES_MAX) times = SH_DSL_TIMES_MAX;
            for (int32_t k = 0; k < times && tgt->alive; k++) {
                double iter_amt = (k == 0) ? amt : sh_dsl_eval_value(rt, a->amount_val, tslot, source_slot);
                if (!(iter_amt > 0.0)) continue;
                double dealt = sh_deal_damage(b, src_slot, tslot, iter_amt, a->dmg_type,
                                              1.0, 0.0, 0.0, 0.0, 0.0, false);
                /* Emit dsl-tagged HIT & DAMAGED hooks (external listeners see it; DSL listeners ignore SH_HOOK_TAG_DSL) */
                if (rt->bus && sh_hooks_has(rt->bus, SH_HOOK_HIT)) {
                    ShHookCtx sub;
                    sh_hook_ctx_init(&sub);
                    sub.source_slot = src_slot;
                    sub.target_slot = tslot;
                    sub.unit_slot = src_slot;
                    sub.amount = dealt;
                    sub.dmg_type = a->dmg_type;
                    sub.user_data = SH_HOOK_TAG_DSL;
                    sh_hooks_emit(rt->bus, b, SH_HOOK_HIT, &sub);
                }
                if (rt->bus && sh_hooks_has(rt->bus, SH_HOOK_DAMAGED)) {
                    ShHookCtx sub;
                    sh_hook_ctx_init(&sub);
                    sub.source_slot = src_slot;
                    sub.target_slot = tslot;
                    sub.unit_slot = tslot;
                    sub.amount = dealt;
                    sub.dmg_type = a->dmg_type;
                    sub.user_data = SH_HOOK_TAG_DSL;
                    sh_hooks_emit(rt->bus, b, SH_HOOK_DAMAGED, &sub);
                }
            }
            break;
        }
        case SH_DSL_ACT_HEAL: {
            double amt = sh_dsl_eval_value(rt, a->amount_val, tslot, source_slot);
            if (!(amt > 0.0)) break;
            double healed = sh_heal_unit(b, src_slot, tslot, amt, false);
            if (rt->bus && sh_hooks_has(rt->bus, SH_HOOK_HEAL)) {
                ShHookCtx sub;
                sh_hook_ctx_init(&sub);
                sub.source_slot = src_slot;
                sub.target_slot = tslot;
                sub.unit_slot = tslot;
                sub.amount = healed;
                sub.user_data = SH_HOOK_TAG_DSL;
                sh_hooks_emit(rt->bus, b, SH_HOOK_HEAL, &sub);
            }
            break;
        }
        case SH_DSL_ACT_ADD_BUFF: {
            ShBuff bf;
            memset(&bf, 0, sizeof(bf));
            uint32_t kh = a->key_hash != 0u
                ? a->key_hash
                : (sh_key_hash("dsl:buff") ^ sh_key_hash(rt->compiled->program.plugin_id));
            bf.key_hash = kh;
            bf.source_uid = src_slot;
            bf.duration = (a->duration_val >= 0)
                ? sh_dsl_eval_value(rt, a->duration_val, tslot, source_slot)
                : INFINITY;
            if (a->duration_val >= 0 && !(bf.duration > 0.0)) break;
            bf.stacks = 1;
            bf.max_stacks = a->max_stacks > 1 ? a->max_stacks : 1;
            bf.refresh = (uint8_t)a->refresh;
            bf.persist = a->persist;

            for (int32_t m = 0; m < a->mod_count; m++) {
                const ShDslBuffModSpec *ms = &a->mods[m];
                double val = sh_dsl_eval_value(rt, ms->val_idx, tslot, source_slot);
                ShDslBoundKind bk = bound_for_buff_mod(ms->is_mul, ms->mod_id);
                val = sh_dsl_clamp_bound(bk, val);
                if (ms->is_mul) {
                    bf.mul_mask |= (1u << (unsigned int)ms->mod_id);
                    bf.mul_vals[ms->mod_id] = val;
                } else {
                    bf.add_mask |= (1u << (unsigned int)ms->mod_id);
                    bf.add_vals[ms->mod_id] = val;
                }
            }
            track_plugin_buff_key(rt, kh);
            sh_unit_add_buff(b, tgt, &bf);
            break;
        }
        case SH_DSL_ACT_APPLY_STATUS: {
            double dur = sh_dsl_eval_value(rt, a->duration_val, tslot, source_slot);
            if (!(dur > 0.0)) break;
            double val = (a->extra_val >= 0) ? sh_dsl_eval_value(rt, a->extra_val, tslot, source_slot) : 0.0;
            bool ok = sh_unit_apply_status(b, tgt, a->status_id, dur, val, src_slot);
            if (ok && rt->bus && sh_hooks_has(rt->bus, SH_HOOK_STATUS_APPLIED)) {
                ShHookCtx sub;
                sh_hook_ctx_init(&sub);
                sub.source_slot = src_slot;
                sub.target_slot = tslot;
                sub.unit_slot = tslot;
                sub.status = a->status_id;
                sub.duration = dur;
                sub.value = val;
                sub.user_data = SH_HOOK_TAG_DSL;
                sh_hooks_emit(rt->bus, b, SH_HOOK_STATUS_APPLIED, &sub);
            }
            break;
        }
        case SH_DSL_ACT_GAIN_SP: {
            double amt = sh_dsl_eval_value(rt, a->amount_val, tslot, source_slot);
            if (!(amt > 0.0)) break;
            if (rt->skill_rt && tslot == rt->unit_slot) {
                sh_skill_rt_gain_sp(rt->skill_rt, b, tgt, amt, SH_SP_REASON_GRANT);
            } else if (tgt->ally_idx >= 0 && b->ally_ranges) {
                ShSkill *sk = &b->ally_ranges[tgt->ally_idx].skill;
                if (sk->enabled && !(sk->active && sk->duration > 0.0)) {
                    sk->sp += amt;
                    if (sk->sp_cost > 0.0 && sk->sp > sk->sp_cost) sk->sp = sk->sp_cost;
                }
            }
            break;
        }
        case SH_DSL_ACT_APPLY_ELEMENT: {
            double amt = sh_dsl_eval_value(rt, a->amount_val, tslot, source_slot);
            if (!(amt > 0.0)) break;
            sh_apply_element(b, src_slot, tslot, a->elem_id, amt);
            break;
        }
        case SH_DSL_ACT_PUSH: {
            double f = sh_dsl_eval_value(rt, a->amount_val, tslot, source_slot);
            f = sh_dsl_clamp_bound(SH_DSL_BOUND_FORCE, f);
            sh_push_unit(b, src_slot, tslot, sh_js_round_i32(f), a->push_directional, a->push_effect);
            break;
        }
        case SH_DSL_ACT_PULL: {
            double f = sh_dsl_eval_value(rt, a->amount_val, tslot, source_slot);
            f = sh_dsl_clamp_bound(SH_DSL_BOUND_FORCE, f);
            sh_pull_to_front(b, src_slot, tslot, sh_js_round_i32(f));
            break;
        }
        case SH_DSL_ACT_ADD_SHIELD: {
            double amt = sh_dsl_eval_value(rt, a->amount_val, tslot, source_slot);
            if (!(amt > 0.0)) break;
            uint32_t kh = a->key_hash != 0u
                ? a->key_hash
                : (sh_key_hash("dsl:shield") ^ sh_key_hash(rt->compiled->program.plugin_id));
            ShBuff sb;
            memset(&sb, 0, sizeof(sb));
            sb.key_hash = kh;
            sb.source_uid = src_slot;
            sb.duration = (a->duration_val >= 0)
                ? sh_dsl_eval_value(rt, a->duration_val, tslot, source_slot)
                : INFINITY;
            sb.stacks = 1;
            sb.max_stacks = 1;
            sb.refresh = SH_REFRESH_REPLACE;
            sb.shield = amt;
            sb.visible = true;
            track_plugin_buff_key(rt, kh);
            sh_unit_add_buff(b, tgt, &sb);
            break;
        }
        case SH_DSL_ACT_MODIFY_DMG: {
            if (!hook_ctx) break;
            double v = sh_dsl_eval_value(rt, a->amount_val, tslot, source_slot);
            if (a->modify_is_mul) {
                v = sh_dsl_clamp_bound(SH_DSL_BOUND_ATK_SCALE, v);
                if (v >= 0.0) hook_ctx->mul *= v;
            } else {
                hook_ctx->amount += v;
                if (hook_ctx->amount < 0.0) hook_ctx->amount = 0.0;
            }
            break;
        }
        case SH_DSL_ACT_SET_FLAG: {
            uint32_t kh = a->key_hash != 0u
                ? a->key_hash
                : (sh_key_hash("dsl:flag") ^ sh_key_hash(rt->compiled->program.plugin_id));
            if (a->flag_clear) {
                int32_t bidx = sh_unit_find_buff(b, tgt, kh);
                if (bidx >= 0) sh_unit_remove_buff_idx(b, tgt, bidx);
            } else {
                ShBuff fb;
                memset(&fb, 0, sizeof(fb));
                fb.key_hash = kh;
                fb.source_uid = src_slot;
                fb.duration = (a->duration_val >= 0)
                    ? sh_dsl_eval_value(rt, a->duration_val, tslot, source_slot)
                    : INFINITY;
                fb.stacks = 1;
                fb.max_stacks = 1;
                fb.refresh = SH_REFRESH_REPLACE;
                fb.flags = a->flag_bits;
                fb.persist = a->persist;
                track_plugin_buff_key(rt, kh);
                sh_unit_add_buff(b, tgt, &fb);
            }
            break;
        }
        case SH_DSL_ACT_ADD_LAYER: {
            double amt = sh_dsl_eval_value(rt, a->amount_val, tslot, source_slot);
            int32_t delta = sh_js_round_i32(amt);
            uint32_t kh = a->key_hash != 0u ? a->key_hash : sh_key_hash(rt->compiled->program.plugin_id);
            if (delta != 0) {
                add_layer_count(rt, kh, delta);
                if (rt->bus && sh_hooks_has(rt->bus, SH_HOOK_LAYER_GAIN)) {
                    ShHookCtx lctx;
                    sh_hook_ctx_init(&lctx);
                    lctx.unit_slot = src_slot;
                    lctx.source_slot = src_slot;
                    lctx.target_slot = tslot;
                    lctx.n = (double)delta;
                    lctx.user_data = SH_HOOK_TAG_DSL;
                    sh_hooks_emit(rt->bus, b, SH_HOOK_LAYER_GAIN, &lctx);
                }
            }
            break;
        }
        default:
            break;
    }
}

static bool run_action_slice(ShDslRuntime *rt, int16_t start, int16_t count, int32_t depth,
                             ShHookCtx *hook_ctx, int32_t target_slot, int32_t source_slot) {
    if (!rt || !rt->compiled || count <= 0 || depth > SH_DSL_MAX_THEN_DEPTH) return true;
    const ShDslProgram *prog = &rt->compiled->program;
    if (start < 0 || start + count > prog->action_count) return false;

    for (int32_t i = start; i < start + count; i++) {
        if (!charge_budget(rt)) return false;
        rt->actions_executed++;

        const ShDslAction *a = &prog->actions[i];
        int32_t targets[64];
        int32_t tcount = resolve_targets(rt, a, target_slot, source_slot, targets, 64);

        if (a->op == SH_DSL_ACT_MODIFY_DMG || a->op == SH_DSL_ACT_ADD_LAYER) {
            int32_t t = tcount > 0 ? targets[0] : rt->unit_slot;
            execute_action_on_target(rt, a, hook_ctx, t, source_slot);
            if (a->then_count > 0) {
                if (!run_action_slice(rt, a->then_start, a->then_count, depth + 1, hook_ctx, t, source_slot)) {
                    return false;
                }
            }
        } else {
            for (int32_t t = 0; t < tcount; t++) {
                execute_action_on_target(rt, a, hook_ctx, targets[t], source_slot);
                if (rt->budget_disabled) return false;
                if (a->then_count > 0) {
                    if (!run_action_slice(rt, a->then_start, a->then_count, depth + 1, hook_ctx, targets[t], source_slot)) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

static bool trigger_matches_owner(ShDslTrigger trig, int32_t owner_slot, const ShHookCtx *ctx) {
    if (!ctx) return true;
    switch (trig) {
        case SH_DSL_TRIG_BATTLE_START:
        case SH_DSL_TRIG_TICK:
            return true;
        case SH_DSL_TRIG_DEPLOY:
        case SH_DSL_TRIG_DEATH:
        case SH_DSL_TRIG_SKILL_START:
        case SH_DSL_TRIG_SKILL_END:
            return ctx->unit_slot == owner_slot || ctx->source_slot == owner_slot;
        case SH_DSL_TRIG_ATTACK:
        case SH_DSL_TRIG_HIT:
        case SH_DSL_TRIG_KILL:
            return ctx->source_slot == owner_slot || ctx->unit_slot == owner_slot;
        case SH_DSL_TRIG_DAMAGED:
        case SH_DSL_TRIG_HEAL:
        case SH_DSL_TRIG_STATUS_APPLIED:
            return ctx->target_slot == owner_slot || ctx->unit_slot == owner_slot;
        default:
            return false;
    }
}

static void dispatch_trigger(ShDslRuntime *rt, ShDslTrigger trig, ShBattle *b, ShHookCtx *ctx) {
    if (!rt || !rt->compiled || !b || rt->budget_disabled) return;

    /* Anti-reentrancy guard: ignore DSL-originated hit/damaged/heal/statusApplied hooks */
    if (ctx && ctx->user_data == SH_HOOK_TAG_DSL &&
        (trig == SH_DSL_TRIG_HIT || trig == SH_DSL_TRIG_DAMAGED ||
         trig == SH_DSL_TRIG_HEAL || trig == SH_DSL_TRIG_STATUS_APPLIED)) {
        rt->reentrancy_blocked++;
        return;
    }

    if (!trigger_matches_owner(trig, rt->unit_slot, ctx)) return;

    ShUnit *owner = valid_slot(b, rt->unit_slot) ? &b->units[rt->unit_slot] : NULL;
    bool allow_down = (trig == SH_DSL_TRIG_BATTLE_START || trig == SH_DSL_TRIG_DEPLOY || trig == SH_DSL_TRIG_DEATH);
    if (!allow_down && (!owner || !owner->alive)) return;

    const ShDslProgram *prog = &rt->compiled->program;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : b->dt;
    int32_t target_slot = ctx ? ctx->target_slot : -1;
    int32_t source_slot = ctx ? ctx->source_slot : rt->unit_slot;

    for (int32_t r = 0; r < prog->rule_count; r++) {
        if (rt->budget_disabled) return;
        const ShDslRule *rule = &prog->rules[r];
        if (rule->trigger != trig) continue;

        ShDslRuleState *st = &rt->rule_state[r];
        if (owner && owner->deploy_seq != st->deploy_seq) {
            st->deploy_seq = owner->deploy_seq;
            st->last_fire_at = -INFINITY;
            st->tick_acc = 0.0;
            st->fired_once = false;
        }
        if (rule->once && st->fired_once) continue;

        if (trig == SH_DSL_TRIG_TICK && rule->interval > 0.0) {
            st->tick_acc += dt;
            if (st->tick_acc + 1e-9 < rule->interval) continue;
            st->tick_acc -= rule->interval;
        }

        if (rule->cooldown > 0.0 && (b->time - st->last_fire_at) < rule->cooldown - 1e-9) {
            continue;
        }

        if (!eval_rule_conds(rt, rule, target_slot, source_slot)) continue;

        bool ok = run_action_slice(rt, rule->action_start, rule->action_count, 0,
                                   ctx, target_slot, source_slot);
        if (ok) {
            rt->rules_fired++;
            if (rule->cooldown > 0.0) st->last_fire_at = b->time;
            if (rule->once) st->fired_once = true;
        }
    }
}

#define DEFINE_DSL_HOOK_TRAMPOLINE(fn_name, trig_enum) \
    static void fn_name(ShBattle *b, ShHookCtx *ctx, void *user_ctx) { \
        dispatch_trigger((ShDslRuntime *)user_ctx, (trig_enum), b, ctx); \
    }

DEFINE_DSL_HOOK_TRAMPOLINE(dsl_hook_battle_start,   SH_DSL_TRIG_BATTLE_START)
DEFINE_DSL_HOOK_TRAMPOLINE(dsl_hook_deploy,         SH_DSL_TRIG_DEPLOY)
DEFINE_DSL_HOOK_TRAMPOLINE(dsl_hook_tick,           SH_DSL_TRIG_TICK)
DEFINE_DSL_HOOK_TRAMPOLINE(dsl_hook_attack,         SH_DSL_TRIG_ATTACK)
DEFINE_DSL_HOOK_TRAMPOLINE(dsl_hook_hit,            SH_DSL_TRIG_HIT)
DEFINE_DSL_HOOK_TRAMPOLINE(dsl_hook_damaged,        SH_DSL_TRIG_DAMAGED)
DEFINE_DSL_HOOK_TRAMPOLINE(dsl_hook_heal,           SH_DSL_TRIG_HEAL)
DEFINE_DSL_HOOK_TRAMPOLINE(dsl_hook_kill,           SH_DSL_TRIG_KILL)
DEFINE_DSL_HOOK_TRAMPOLINE(dsl_hook_death,          SH_DSL_TRIG_DEATH)
DEFINE_DSL_HOOK_TRAMPOLINE(dsl_hook_skill_start,    SH_DSL_TRIG_SKILL_START)
DEFINE_DSL_HOOK_TRAMPOLINE(dsl_hook_skill_end,      SH_DSL_TRIG_SKILL_END)
DEFINE_DSL_HOOK_TRAMPOLINE(dsl_hook_status_applied, SH_DSL_TRIG_STATUS_APPLIED)

static const ShHookFn k_dsl_trampolines[SH_DSL_TRIG_COUNT] = {
    dsl_hook_battle_start,
    dsl_hook_deploy,
    dsl_hook_tick,
    dsl_hook_attack,
    dsl_hook_hit,
    dsl_hook_damaged,
    dsl_hook_heal,
    dsl_hook_kill,
    dsl_hook_death,
    dsl_hook_skill_start,
    dsl_hook_skill_end,
    dsl_hook_status_applied
};

bool sh_dsl_install(ShDslRuntime *rt, const ShDslCompiled *compiled,
                    ShBattle *b, ShHookBus *bus, int32_t unit_slot,
                    ShSkillRuntime *opt_skill_rt) {
    if (!rt || !compiled || !compiled->valid || !b || !bus) return false;
    memset(rt, 0, sizeof(*rt));
    rt->compiled = compiled;
    rt->owns_compiled = false;
    rt->battle = b;
    rt->bus = bus;
    rt->unit_slot = unit_slot;
    rt->skill_rt = opt_skill_rt;
    rt->budget_limit = compiled->program.budget > 0 ? compiled->program.budget : SH_DSL_DEFAULT_BUDGET;

    int32_t cur_seq = valid_slot(b, unit_slot) ? b->units[unit_slot].deploy_seq : 0;
    for (int32_t r = 0; r < SH_DSL_MAX_RULES; r++) {
        rt->rule_state[r].deploy_seq = cur_seq;
        rt->rule_state[r].last_fire_at = -INFINITY;
    }

    uint32_t used_trigs = 0u;
    for (int32_t r = 0; r < compiled->program.rule_count; r++) {
        ShDslTrigger tr = compiled->program.rules[r].trigger;
        if ((unsigned int)tr < (unsigned int)SH_DSL_TRIG_COUNT) {
            used_trigs |= (1u << (unsigned int)tr);
        }
    }

    for (int32_t t = 0; t < SH_DSL_TRIG_COUNT; t++) {
        if ((used_trigs & (1u << (unsigned int)t)) == 0u) continue;
        uint32_t h = sh_hooks_on(bus, k_trig_to_hook[t], k_dsl_trampolines[t], rt, 0, unit_slot, false);
        if (h == 0u) {
            sh_dsl_uninstall(rt);
            return false;
        }
        rt->hook_handles[t] = h;
    }

    rt->installed = true;
    return true;
}

bool sh_dsl_install_program(ShDslRuntime *rt, const ShDslProgram *prog,
                            const ShBlackboard *bb, ShBattle *b, ShHookBus *bus,
                            int32_t unit_slot, ShSkillRuntime *opt_skill_rt,
                            ShDslValidationResult *out_err) {
    if (!rt) return false;
    ShDslCompiled tmp;
    if (!sh_dsl_compile(prog, bb, &tmp, out_err)) return false;
    if (!sh_dsl_install(rt, &tmp, b, bus, unit_slot, opt_skill_rt)) return false;
    rt->owned_compiled = tmp;
    rt->compiled = &rt->owned_compiled;
    rt->owns_compiled = true;
    return true;
}

void sh_dsl_uninstall(ShDslRuntime *rt) {
    if (!rt) return;
    if (rt->bus) {
        for (int32_t t = 0; t < SH_DSL_TRIG_COUNT; t++) {
            if (rt->hook_handles[t] != 0u) {
                sh_hooks_off(rt->bus, rt->hook_handles[t]);
                rt->hook_handles[t] = 0u;
            }
        }
    }
    rt->installed = false;
    rt->bus = NULL;
    rt->battle = NULL;
}

int32_t sh_dsl_budget_used(const ShDslRuntime *rt) {
    return rt ? rt->budget_used : 0;
}

int32_t sh_dsl_budget_remaining(const ShDslRuntime *rt) {
    if (!rt || rt->budget_disabled) return 0;
    int32_t rem = rt->budget_limit - rt->budget_used;
    return rem > 0 ? rem : 0;
}

bool sh_dsl_budget_disabled(const ShDslRuntime *rt) {
    return rt != NULL && rt->budget_disabled;
}
