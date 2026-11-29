#!/usr/bin/env bash
# Zero-dependency pure C11 build script for Stronghold-Engine-C
# Works without make, cmake, or node-gyp — only requires gcc (or clang) + node.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

CC="${CC:-gcc}"
AR="${AR:-ar}"
NODE="${NODE:-node}"
BUILD_DIR="build"
mkdir -p "$BUILD_DIR"

DET_FLAGS=(-std=c11 -O3 -ffp-contract=off -fno-fast-math -fPIC -fvisibility=hidden
           -fno-semantic-interposition -Wall -Wextra -Werror -Wno-unused-parameter -Iinclude)

RL_SIMD_FLAGS=(-std=c11 -O3 -fPIC -fvisibility=hidden -fno-semantic-interposition
               -Wall -Wextra -Werror -Wno-unused-parameter -Iinclude)
ARCH="$(uname -m)"
if [[ "$ARCH" == "x86_64" ]]; then
  # SSE4.1 gives 1-cycle IEEE-754 exact roundsd (floor/ceil) without FMA or fast-math
  DET_FLAGS+=(-msse4.1 -flto)
  RL_SIMD_FLAGS+=(-mavx2 -mfma -flto)
fi

CORE_SRCS=(
  src/core/detmath.c
  src/core/rng.c
  src/core/grid.c
  src/core/body.c
  src/core/buffs.c
  src/core/units.c
  src/core/attack.c
  src/core/battle.c
  src/core/sync_hash.c
)

CORE_OBJS=()
for src in "${CORE_SRCS[@]}"; do
  base="$(basename "$src" .c)"
  obj="$BUILD_DIR/core_${base}.o"
  "$CC" "${DET_FLAGS[@]}" -c "$src" -o "$obj"
  CORE_OBJS+=("$obj")
done

RL_OBJ="$BUILD_DIR/rl_rl_kernels.o"
"$CC" "${RL_SIMD_FLAGS[@]}" -c src/core/rl_kernels.c -o "$RL_OBJ"

"$AR" rcs "$BUILD_DIR/libstronghold.a" "${CORE_OBJS[@]}" "$RL_OBJ"
"$CC" -O3 -flto -fno-semantic-interposition -Wl,-Bsymbolic -shared -o "$BUILD_DIR/libstronghold.so" "${CORE_OBJS[@]}" "$RL_OBJ" -lm

NODE_EXEC="$("$NODE" -p "process.execPath")"
NODE_PREFIX="$(dirname "$(dirname "$NODE_EXEC")")"
NODE_INC="${NODE_INC:-$NODE_PREFIX/include/node}"
if [[ ! -f "$NODE_INC/node_api.h" ]]; then
  echo "ERROR: node_api.h not found at $NODE_INC/node_api.h" >&2
  exit 1
fi
"$CC" "${DET_FLAGS[@]}" -Wl,-Bsymbolic -I"$NODE_INC" -DNAPI_VERSION=8 -shared \
  -o "$BUILD_DIR/stronghold_engine.node" src/bindings/napi/addon.c "${CORE_OBJS[@]}" "$RL_OBJ" -lm

"$CC" "${DET_FLAGS[@]}" test/c/test_core.c "${CORE_OBJS[@]}" "$RL_OBJ" -lm -o "$BUILD_DIR/test_core"

echo "[build] Built libstronghold.a, libstronghold.so, stronghold_engine.node, test_core (arch=$ARCH)"
