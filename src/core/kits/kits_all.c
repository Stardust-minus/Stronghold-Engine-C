/*
 * kits_all.c — Master pure-C23 registration hub for all 277 operator kits.
 *
 * Registers every Tier 1..6 chess operator, Stand-In, Version/4-5* DIY, and
 * 6* DIY operator kit into a single O(1) ShOpKitRegistry.
 */

#include "stronghold/sh_kits_shared.h"

SH_API void sh_opkits_register_all(ShOpKitRegistry *reg) {
    if (!reg) return;
    /* Register core pool tiers first (each binds chess_char_* + char_*). */
    sh_opkits_register_tier1_2(reg);
    sh_opkits_register_tier3_4(reg);
    sh_opkits_register_tier5(reg);
    sh_opkits_register_tier6(reg);
    /* Register stand-ins, version/4-5* DIY, and all 6* DIY operators. */
    sh_opkits_register_standin_ver(reg);
    sh_opkits_register_op_a(reg);
    sh_opkits_register_op_b(reg);
    sh_opkits_register_op_c(reg);
}
