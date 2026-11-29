/* src/bindings/wasm/wasm_exports.c — Freestanding WebAssembly export entrypoints
 * Compiles with `emcc` or `clang --target=wasm32` against the exact same src/core/*.c files. */

#include "stronghold/sh_sim.h"
#include "stronghold/sh_rl.h"
#include <stdlib.h>

SH_API void *sh_wasm_alloc(size_t bytes) { return malloc(bytes); }
SH_API void sh_wasm_free(void *ptr) { free(ptr); }

SH_API uint32_t sh_wasm_abi_version(void) { return 1u; }
SH_API uint32_t sh_wasm_sizeof_battle(void) { return (uint32_t)sizeof(ShBattle); }
SH_API uint32_t sh_wasm_sizeof_grid(void) { return (uint32_t)sizeof(ShGrid); }
