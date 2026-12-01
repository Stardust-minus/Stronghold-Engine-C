#!/usr/bin/env bash
# Zero-dependency pure C23/C17 build script for Stronghold-Engine-C
# Works without make, cmake, or node-gyp — only requires gcc (or clang) + node.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

CC="${CC:-gcc}"
AR="${AR:-ar}"
NODE="${NODE:-node}"
BUILD_DIR="build"
mkdir -p "$BUILD_DIR"

# Prefer C23 (-std=c23 on GCC 14+/Clang 18+, -std=c2x on GCC 13, fallback -std=c17)
CSTD="-std=c17"
if "$CC" -std=c23 -x c - -fsyntax-only <<<'int main(void){return 0;}' 2>/dev/null; then
  CSTD="-std=c23"
elif "$CC" -std=c2x -x c - -fsyntax-only <<<'int main(void){return 0;}' 2>/dev/null; then
  CSTD="-std=c2x"
fi

if [[ "${SH_NO_LTO:-0}" == "1" ]]; then
  LTO_FLAG=""
elif command -v make >/dev/null 2>&1; then
  LTO_FLAG="-flto=auto"
else
  # Without GNU make in PATH, GCC's lto-wrapper runs LTRANS serially; -flto=1 avoids the benign warning.
  LTO_FLAG="-flto=1"
fi

DET_FLAGS=("$CSTD" -O3 -ffp-contract=off -fno-fast-math -fPIC -fvisibility=hidden
           -fno-semantic-interposition -Wall -Wextra -Werror -Wno-unused-parameter -Iinclude)

RL_SIMD_FLAGS=("$CSTD" -O3 -fPIC -fvisibility=hidden -fno-semantic-interposition
               -Wall -Wextra -Werror -Wno-unused-parameter -Iinclude)
ARCH="$(uname -m)"
SH_ISA="${SH_ISA:-auto}"
if [[ "$ARCH" == "x86_64" ]]; then
  if [[ "$SH_ISA" == "auto" ]]; then
    # Empirically verified on modern server x86-64 CPUs:
    # 256-bit AVX2 (4-wide FP64 exact) beats 512-bit AVX-512 by +10%..+35% due to zero ZMM FP64 downclocking
    # and tighter 4-lane blocker-zone isolation. Override with SH_ISA=avx512 if desired.
    if grep -qE '\bavx2\b' /proc/cpuinfo 2>/dev/null; then
      SH_ISA="avx2"
    else
      SH_ISA="sse41"
    fi
  fi
  # Strictly non-FMA (-ffp-contract=off -fno-fast-math) IEEE-754 SIMD:
  # AVX-512 (8-wide double), AVX2 (4-wide), or SSE4.1
  case "$SH_ISA" in
    avx512) DET_FLAGS+=(-mavx512f -mavx512dq -mavx512vl) ;;
    avx2)   DET_FLAGS+=(-mavx2) ;;
    sse41)  DET_FLAGS+=(-msse4.1) ;;
    *)      ;;
  esac
  if [[ -n "$LTO_FLAG" ]]; then DET_FLAGS+=("$LTO_FLAG"); fi
  RL_SIMD_FLAGS+=(-mavx2 -mfma)
  if [[ -n "$LTO_FLAG" ]]; then RL_SIMD_FLAGS+=("$LTO_FLAG"); fi
fi

CORE_SRCS=(
  src/core/detmath.c
  src/core/rng.c
  src/core/grid.c
  src/core/body.c
  src/core/buffs.c
  src/core/units.c
  src/core/attack.c
  src/core/hooks.c
  src/core/displacement.c
  src/core/fear.c
  src/core/terrains.c
  src/core/skills.c
  src/core/professions.c
  src/core/battle.c
  src/core/sync_hash.c
  src/core/pool.c
  src/core/lobby.c
  src/core/net_stack.c
  src/core/match_pool.c
  src/core/bot_engine.c
  src/core/combat_wire.c
  src/core/data_loader.c
  src/core/content_core.c
  src/core/content_dsl.c
  src/core/content_enemies.c
  src/core/content_enemies_full.c
  src/core/content_rules.c
  src/core/content_systems_full.c
  src/core/content_tokens.c
  src/core/content_kits.c
  src/core/kits/kits_shared.c
  src/core/kits/kits_tier1_2.c
  src/core/kits/kits_tier3_4.c
  src/core/kits/kits_tier5.c
  src/core/kits/kits_tier6.c
  src/core/kits/kits_standin_ver.c
  src/core/kits/kits_op_a.c
  src/core/kits/kits_op_b.c
  src/core/kits/kits_op_c.c
  src/core/kits/kits_all.c
  src/core/match_rules_ext.c
  src/core/live_match.c
  src/core/crypto_sha256.c
  src/core/versions.c
  src/core/settings_val.c
  src/core/cluster_ops.c
  src/core/persist_redis.c
)

OS_NAME="$(uname -s)"
if [[ "$OS_NAME" == "Linux" ]]; then
  CORE_SRCS+=(src/core/ws_deflate.c src/core/epoll_server.c src/core/cluster_proxy.c)
fi

JOBS="$(nproc 2>/dev/null || echo 4)"
CORE_OBJS=()
PIDS=()
for src in "${CORE_SRCS[@]}"; do
  base="$(basename "$src" .c)"
  obj="$BUILD_DIR/core_${base}.o"
  CORE_OBJS+=("$obj")
  "$CC" "${DET_FLAGS[@]}" -pthread -c "$src" -o "$obj" &
  PIDS+=($!)
  if (( ${#PIDS[@]} >= JOBS )); then
    wait "${PIDS[0]}"
    PIDS=("${PIDS[@]:1}")
  fi
done
RL_OBJ="$BUILD_DIR/rl_rl_kernels.o"
"$CC" "${RL_SIMD_FLAGS[@]}" -c src/core/rl_kernels.c -o "$RL_OBJ" &
PIDS+=($!)
for pid in "${PIDS[@]}"; do
  wait "$pid"
done

rm -f "$BUILD_DIR/libstronghold.a"
"$AR" rcs "$BUILD_DIR/libstronghold.a" "${CORE_OBJS[@]}" "$RL_OBJ"
"$CC" -O3 ${LTO_FLAG:+"$LTO_FLAG"} -pthread -fno-semantic-interposition -Wl,-Bsymbolic -shared -o "$BUILD_DIR/libstronghold.so" "${CORE_OBJS[@]}" "$RL_OBJ" -lm -ldl

NODE_EXEC="$("$NODE" -p "process.execPath")"
NODE_PREFIX="$(dirname "$(dirname "$NODE_EXEC")")"
NODE_INC="${NODE_INC:-$NODE_PREFIX/include/node}"
if [[ ! -f "$NODE_INC/node_api.h" ]]; then
  echo "ERROR: node_api.h not found at $NODE_INC/node_api.h" >&2
  exit 1
fi
"$CC" "${DET_FLAGS[@]}" -pthread -Wl,-Bsymbolic -I"$NODE_INC" -DNAPI_VERSION=8 -shared \
  -o "$BUILD_DIR/stronghold_engine.node" src/bindings/napi/addon.c "${CORE_OBJS[@]}" "$RL_OBJ" -lm -ldl

if [[ "$OS_NAME" == "Linux" ]]; then
  "$CC" "${DET_FLAGS[@]}" -pthread src/server_main.c "$BUILD_DIR/libstronghold.a" -lm -ldl -o "$BUILD_DIR/stronghold_server"
fi

# Build pure-C unit tests in parallel
TESTS=(
  test_core test_pool test_lobby test_net test_match_pool test_bot test_wire
  test_hooks test_mechanics test_skills test_data test_content_core
  test_content_rules test_kits test_live_match test_cluster test_persist
  test_match_rules test_enemies_full test_systems_full test_kits_shared
  test_kits_tier1_2 test_kits_tier3_4 test_kits_tier5 test_kits_tier6
  test_kits_standin_ver test_kits_op_a test_kits_op_b test_kits_op_c
  test_golden_c test_golden_matches_c
)
if [[ "$OS_NAME" == "Linux" ]]; then
  TESTS+=(test_server test_cluster_proxy)
fi
PIDS=()
for t in "${TESTS[@]}"; do
  "$CC" "${DET_FLAGS[@]}" -pthread "test/c/${t}.c" "$BUILD_DIR/libstronghold.a" -lm -ldl -o "$BUILD_DIR/${t}" &
  PIDS+=($!)
  if (( ${#PIDS[@]} >= JOBS )); then
    wait "${PIDS[0]}"
    PIDS=("${PIDS[@]:1}")
  fi
done
for b in bench_throughput bench_lobby bench_net bench_bot; do
  "$CC" "${DET_FLAGS[@]}" -pthread "test/bench/${b}.c" "$BUILD_DIR/libstronghold.a" -lm -ldl -o "$BUILD_DIR/${b}" &
  PIDS+=($!)
  if (( ${#PIDS[@]} >= JOBS )); then
    wait "${PIDS[0]}"
    PIDS=("${PIDS[@]:1}")
  fi
done
for pid in "${PIDS[@]}"; do
  wait "$pid"
done

echo "[build] Built libstronghold.a, libstronghold.so, stronghold_engine.node, stronghold_server, ${#TESTS[@]} C tests, 4 C benches (arch=$ARCH, isa=$SH_ISA, std=$CSTD)"
