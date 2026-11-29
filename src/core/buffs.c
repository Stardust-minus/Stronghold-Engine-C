/* src/core/buffs.c — Buff pool, refresh semantics, status catalogue & resistance
 * (exact port of server/sim/buffs.js and server/sim/battle/status.js) */

#include "stronghold/sh_sim.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

uint32_t sh_key_hash(const char *str) {
    uint32_t h = 2166136261u;
    if (!str) return h;
    for (const unsigned char *p = (const unsigned char *)str; *p; p++) {
        h ^= (uint32_t)(*p);
        h *= 16777619u;
    }
    return h;
}

static inline double clamp01(double v) {
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

static int32_t alloc_buff_slot(ShBattle *b) {
    if (b->buff_pool_count >= 32767) return -1;
    if (b->buff_pool_count >= b->buff_pool_cap) {
        int32_t ncap = b->buff_pool_cap ? b->buff_pool_cap * 2 : 16;
        if (ncap > 32767) ncap = 32767;
        ShBuff *np = (ShBuff *)realloc(b->buff_pool, (size_t)ncap * sizeof(ShBuff));
        if (!np) return -1;
        b->buff_pool = np;
        b->buff_pool_cap = ncap;
    }
    return b->buff_pool_count++;
}

int32_t sh_unit_find_buff(const ShBattle *b, const ShUnit *u, uint32_t key_hash) {
    if (!b || !u || !b->buff_pool) return -1;
    for (int32_t i = 0; i < u->buff_count; i++) {
        if (b->buff_pool[u->buff_ids[i]].key_hash == key_hash) return i;
    }
    return -1;
}

static bool status_is_resisted(ShStatusId st) {
    switch (st) {
        case SH_STATUS_STUN:
        case SH_STATUS_FREEZE:
        case SH_STATUS_COLD:
        case SH_STATUS_SLEEP:
        case SH_STATUS_FEAR:
        case SH_STATUS_TREMBLE:
        case SH_STATUS_ATTRACT:
        case SH_STATUS_LEVITATE:
        case SH_STATUS_BIND:
        case SH_STATUS_SILENCE:
        case SH_STATUS_DISARM:
        case SH_STATUS_SLUGGISH:
        case SH_STATUS_SLOW:
        case SH_STATUS_GROUNDBIND:
            return true;
        default:
            return false;
    }
}

static uint32_t status_immune_bit(ShStatusId st) {
    switch (st) {
        case SH_STATUS_STUN:     return SH_IMMUNE_STUN;
        case SH_STATUS_FREEZE:   return SH_IMMUNE_FROZEN;
        case SH_STATUS_SLEEP:    return SH_IMMUNE_SLEEP;
        case SH_STATUS_SILENCE:  return SH_IMMUNE_SILENCE;
        case SH_STATUS_FEAR:     return SH_IMMUNE_FEARED;
        case SH_STATUS_TREMBLE:  return SH_IMMUNE_FEARED;
        case SH_STATUS_LEVITATE: return SH_IMMUNE_LEVITATE;
        case SH_STATUS_PALSY:    return SH_IMMUNE_PALSY;
        default:                 return 0u;
    }
}

static double unit_resist_value(const ShBattle *b, const ShUnit *u) {
    if (!b->buff_pool) return 0.0;
    double best = 0.0;
    for (int32_t i = 0; i < u->buff_count; i++) {
        const ShBuff *bf = &b->buff_pool[u->buff_ids[i]];
        if (bf->status == SH_STATUS_RESIST && bf->value > best) best = bf->value;
    }
    return clamp01(best);
}

bool sh_unit_remove_buff_idx(ShBattle *b, ShUnit *u, int32_t idx) {
    if (!u || idx < 0 || idx >= u->buff_count) return false;
    if (idx < u->buff_count - 1) {
        memmove(&u->buff_ids[idx], &u->buff_ids[idx + 1], (size_t)(u->buff_count - 1 - idx) * sizeof(u->buff_ids[0]));
    }
    u->buff_count--;
    if (b && u->buff_count == 0 && b->active_buff_units > 0) b->active_buff_units--;
    if (b && u->side == SH_SIDE_ALLY) { b->block_zone_dirty = true; b->block_gen++; }
    u->dirty = true;
    return true;
}

bool sh_unit_add_buff(ShBattle *b, ShUnit *u, const ShBuff *in) {
    if (!b || !u || !in) return false;
    ShBuff nb = *in;
    nb.seq = ++b->buff_seq;
    if (nb.stacks < 1) nb.stacks = 1;
    if (nb.max_stacks < 1) nb.max_stacks = 1;
    if (isnan(nb.duration)) nb.duration = INFINITY;
    nb.time_left = nb.duration;

    int32_t existing = sh_unit_find_buff(b, u, nb.key_hash);
    if (existing >= 0 && nb.refresh != SH_REFRESH_INDEPENDENT) {
        ShBuff *eb = &b->buff_pool[u->buff_ids[existing]];
        if (nb.refresh == SH_REFRESH_KEEP) return false;
        if (nb.refresh == SH_REFRESH_STACK) {
            int32_t ns = eb->stacks + nb.stacks;
            if (ns > eb->max_stacks) ns = eb->max_stacks;
            eb->stacks = ns;
            eb->time_left = nb.duration;
            eb->duration = nb.duration;
            u->dirty = true;
            return true;
        }
        if (nb.refresh == SH_REFRESH_EXTEND) {
            double tl = eb->time_left > nb.duration ? eb->time_left : nb.duration;
            *eb = nb;
            eb->time_left = tl;
            u->dirty = true;
            return true;
        }
        *eb = nb;
        u->dirty = true;
        return true;
    }

    if (nb.refresh == SH_REFRESH_INDEPENDENT && nb.max_stacks > 0 && b->buff_pool) {
        int32_t count = 0, oldest = -1;
        for (int32_t i = 0; i < u->buff_count; i++) {
            if (b->buff_pool[u->buff_ids[i]].key_hash == nb.key_hash) {
                if (oldest < 0) oldest = i;
                count++;
            }
        }
        if (count >= nb.max_stacks && oldest >= 0) {
            sh_unit_remove_buff_idx(b, u, oldest);
        }
    }

    if (u->buff_count >= SH_MAX_BUFFS_PER_UNIT) return false;
    int32_t bslot = alloc_buff_slot(b);
    if (bslot < 0) return false;
    if (u->buff_count == 0) b->active_buff_units++;
    b->buff_pool[bslot] = nb;
    u->buff_ids[u->buff_count++] = (int16_t)bslot;
    if (u->side == SH_SIDE_ALLY) { b->block_zone_dirty = true; b->block_gen++; }
    u->dirty = true;
    return true;
}

static uint32_t status_key_hash(ShStatusId st) {
    return 0x57A70000u + (uint32_t)st;
}

bool sh_unit_apply_status(ShBattle *b, ShUnit *u, ShStatusId status, double duration, double value, int32_t source_slot) {
    if (!b || !u || !u->alive || status <= SH_STATUS_NONE || status >= SH_STATUS_COUNT) return false;

    uint32_t imm = status_immune_bit(status);
    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    if (imm && ub && (ub->immunities & imm)) return false;

    if ((status == SH_STATUS_LEVITATE || status == SH_STATUS_GROUNDBIND) && isfinite(duration)) {
        const ShUnitStats *us = sh_unit_stats(b, u);
        if (us->mass_level > SH_LEVITATE_HALF_WEIGHT) duration *= 0.5;
    }

    if (status_is_resisted(status) && isfinite(duration)) {
        double r = unit_resist_value(b, u);
        if (r > 0.0) duration *= (1.0 - r);
    }

    if (status == SH_STATUS_COLD) {
        int32_t cidx = sh_unit_find_buff(b, u, status_key_hash(SH_STATUS_COLD));
        if (cidx >= 0) {
            double rem = b->buff_pool[u->buff_ids[cidx]].time_left;
            double fdur = (isfinite(rem) && isfinite(duration)) ? (rem > duration ? rem : duration)
                        : (isfinite(duration) ? duration : (isfinite(rem) ? rem : SH_COLD_FREEZE_DURATION));
            sh_unit_remove_buff_idx(b, u, cidx);
            return sh_unit_apply_status(b, u, SH_STATUS_FREEZE, fdur, 0.0, source_slot);
        }
    }

    if (status == SH_STATUS_PALSY) {
        int32_t stacks = value > 0.0 ? (int32_t)sh_js_round(value) : 1;
        if (stacks < 1) stacks = 1;
        ShBuff pb;
        memset(&pb, 0, sizeof(pb));
        pb.key_hash = status_key_hash(SH_STATUS_PALSY);
        pb.source_uid = source_slot;
        pb.duration = INFINITY;
        pb.stacks = stacks;
        pb.max_stacks = SH_PALSY_MAX;
        pb.refresh = SH_REFRESH_STACK;
        pb.status = (uint8_t)SH_STATUS_PALSY;
        pb.visible = true;
        return sh_unit_add_buff(b, u, &pb);
    }

    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = status_key_hash(status);
    bf.source_uid = source_slot;
    bf.duration = duration;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_EXTEND;
    bf.status = (uint8_t)status;
    bf.visible = true;

    switch (status) {
        case SH_STATUS_STUN:
            bf.flags = SH_FLAG_STUN | SH_FLAG_NO_BLOCK;
            break;
        case SH_STATUS_FREEZE:
            bf.flags = SH_FLAG_FREEZE | SH_FLAG_STUN;
            if (u->side == SH_SIDE_ENEMY) {
                bf.add_mask |= (1u << SH_ADD_RES_FLAT);
                bf.add_vals[SH_ADD_RES_FLAT] = -SH_FREEZE_RES_DOWN;
            }
            break;
        case SH_STATUS_COLD:
            bf.flags = SH_FLAG_COLD;
            bf.add_mask |= (1u << SH_ADD_ASPD);
            bf.add_vals[SH_ADD_ASPD] = SH_COLD_ASPD;
            break;
        case SH_STATUS_SLEEP:
            bf.flags = SH_FLAG_SLEEP | SH_FLAG_NO_BLOCK;
            break;
        case SH_STATUS_SLOW: {
            double v = isnan(value) ? 0.5 : clamp01(value);
            bf.value = v;
            bf.mul_mask |= (1u << SH_MUL_MOVE);
            bf.mul_vals[SH_MUL_MOVE] = 1.0 - v;
            break;
        }
        case SH_STATUS_SLUGGISH:
            bf.mul_mask |= (1u << SH_MUL_MOVE);
            bf.mul_vals[SH_MUL_MOVE] = 0.2;
            break;
        case SH_STATUS_BIND:
            bf.flags = SH_FLAG_BIND | SH_FLAG_NO_MOVE;
            bf.mul_mask |= (1u << SH_MUL_MOVE);
            bf.mul_vals[SH_MUL_MOVE] = 0.0;
            break;
        case SH_STATUS_FRAGILE: {
            double v = isnan(value) ? 0.3 : value;
            bf.value = v;
            bf.mul_mask |= (1u << SH_MUL_DMG_TAKEN);
            bf.mul_vals[SH_MUL_DMG_TAKEN] = 1.0 + v;
            break;
        }
        case SH_STATUS_ARTS_FRAGILE: {
            double v = isnan(value) ? 0.3 : value;
            bf.value = v;
            bf.mul_mask |= (1u << SH_MUL_ARTS_TAKEN);
            bf.mul_vals[SH_MUL_ARTS_TAKEN] = 1.0 + v;
            break;
        }
        case SH_STATUS_PHYS_FRAGILE: {
            double v = isnan(value) ? 0.3 : value;
            bf.value = v;
            bf.mul_mask |= (1u << SH_MUL_PHYS_TAKEN);
            bf.mul_vals[SH_MUL_PHYS_TAKEN] = 1.0 + v;
            break;
        }
        case SH_STATUS_ELEM_FRAGILE: {
            double v = isnan(value) ? 0.2 : value;
            bf.value = v;
            bf.mul_mask |= (1u << SH_MUL_ELEMENTAL_TAKEN);
            bf.mul_vals[SH_MUL_ELEMENTAL_TAKEN] = 1.0 + v;
            break;
        }
        case SH_STATUS_SILENCE:      bf.flags = SH_FLAG_SILENCE; break;
        case SH_STATUS_FEAR:         bf.flags = SH_FLAG_FEAR | SH_FLAG_UNBLOCKABLE; break;
        case SH_STATUS_TREMBLE:      bf.flags = SH_FLAG_TREMBLE; break;
        case SH_STATUS_DISARM:       bf.flags = SH_FLAG_DISARM; break;
        case SH_STATUS_STEALTH:      bf.flags = SH_FLAG_STEALTH; bf.stealth_restore = SH_STEALTH_RESTORE; break;
        case SH_STATUS_CAMOU:        bf.flags = SH_FLAG_CAMOU; break;
        case SH_STATUS_REVEAL:       bf.flags = SH_FLAG_REVEAL; break;
        case SH_STATUS_INVULNERABLE: bf.flags = SH_FLAG_INVULNERABLE; break;
        case SH_STATUS_LEVITATE:     bf.flags = SH_FLAG_LEVITATE | SH_FLAG_STUN | SH_FLAG_UNBLOCKABLE | SH_FLAG_NO_DISPLACE; break;
        case SH_STATUS_GROUNDBIND:
            bf.flags = SH_FLAG_GROUNDBIND | SH_FLAG_NO_MOVE;
            bf.mul_mask |= (1u << SH_MUL_MOVE);
            bf.mul_vals[SH_MUL_MOVE] = 0.0;
            break;
        case SH_STATUS_TAUNT:
            bf.add_mask |= (1u << SH_ADD_TAUNT);
            bf.add_vals[SH_ADD_TAUNT] = isnan(value) ? 1.0 : value;
            break;
        case SH_STATUS_WEAKEN: {
            double v = isnan(value) ? 0.3 : clamp01(value);
            bf.value = v;
            bf.mul_mask |= (1u << SH_MUL_ATK);
            bf.mul_vals[SH_MUL_ATK] = 1.0 - v;
            break;
        }
        case SH_STATUS_ASPD_DOWN: {
            double v = isnan(value) ? -30.0 : value;
            bf.value = v;
            bf.add_mask |= (1u << SH_ADD_ASPD);
            bf.add_vals[SH_ADD_ASPD] = v;
            break;
        }
        case SH_STATUS_DEF_DOWN: {
            double v = isnan(value) ? 0.3 : clamp01(value);
            bf.value = v;
            bf.mul_mask |= (1u << SH_MUL_DEF);
            bf.mul_vals[SH_MUL_DEF] = 1.0 - v;
            break;
        }
        case SH_STATUS_RES_DOWN: {
            double v = isnan(value) ? 20.0 : value;
            bf.value = v;
            bf.add_mask |= (1u << SH_ADD_RES_FLAT);
            bf.add_vals[SH_ADD_RES_FLAT] = -v;
            break;
        }
        case SH_STATUS_UNBLOCKABLE: bf.flags = SH_FLAG_UNBLOCKABLE; break;
        case SH_STATUS_ATTRACT:     bf.flags = SH_FLAG_ATTRACT | SH_FLAG_UNBLOCKABLE; break;
        case SH_STATUS_RESIST:
            bf.value = isnan(value) ? SH_RESIST_DEFAULT : clamp01(value);
            bf.interval = SH_RESIST_PALSY_DECAY;
            break;
        case SH_STATUS_BURN_BURST:
        case SH_STATUS_NEURAL_BURST:
        case SH_STATUS_NECROSIS_BURST:
        case SH_STATUS_APOPTOSIS_BURST:
        case SH_STATUS_EROSION_BURST:
            bf.flags = SH_FLAG_BURST_LOCK;
            break;
        default:
            break;
    }

    return sh_unit_add_buff(b, u, &bf);
}
