# Stronghold-Engine-C — Zero-dependency Pure C23/C17 Build System
# Targets:
#   make all       -> libstronghold.a, libstronghold.so, stronghold_engine.node, C unit tests
#   make test      -> run pure C unit tests + JS vs C bit-exact parity tests + Python ctypes tests
#   make bench     -> run pinned-CPU JS vs C benchmarks
#   make wasm      -> compile freestanding C core to build/stronghold_engine.wasm (requires emcc or clang)

CC ?= gcc
AR ?= ar
NODE ?= node
PYTHON ?= python3

# Auto-detect C23 (-std=c23 on GCC 14+/Clang 18+, -std=c2x on GCC 13, fallback -std=c17)
CSTD := $(shell printf 'int main(void){return 0;}\n' | $(CC) -std=c23 -x c - -fsyntax-only >/dev/null 2>&1 && echo -std=c23 || (printf 'int main(void){return 0;}\n' | $(CC) -std=c2x -x c - -fsyntax-only >/dev/null 2>&1 && echo -std=c2x || echo -std=c17))

# Deterministic IEEE-754 flags: NEVER fuse FMA or reassociate floats in core simulation!
DET_FLAGS := $(CSTD) -O3 -ffp-contract=off -fno-fast-math -fPIC -fvisibility=hidden \
             -fno-semantic-interposition -Wall -Wextra -Werror -Wno-unused-parameter -Iinclude

# RL SIMD kernel flags (separate translation unit so AVX2/FMA never affects deterministic battle core)
RL_SIMD_FLAGS := $(CSTD) -O3 -fPIC -fvisibility=hidden -fno-semantic-interposition \
                 -Wall -Wextra -Werror -Wno-unused-parameter -Iinclude
UNAME_M := $(shell uname -m)
SH_ISA ?= auto
ifeq ($(UNAME_M),x86_64)
  ifeq ($(SH_ISA),auto)
    SH_ISA := $(shell grep -q '\bavx2\b' /proc/cpuinfo 2>/dev/null && echo avx2 || echo sse41)
  endif
  ifeq ($(SH_ISA),avx512)
    DET_FLAGS += -mavx512f -mavx512dq -mavx512vl -flto=auto
  else ifeq ($(SH_ISA),avx2)
    DET_FLAGS += -mavx2 -flto=auto
  else
    DET_FLAGS += -msse4.1 -flto=auto
  endif
  RL_SIMD_FLAGS += -mavx2 -mfma -flto=auto
endif

# Auto-detect Node.js N-API headers (works with fnm, nvm, system node — zero node-gyp needed!)
NODE_EXEC := $(shell $(NODE) -p "process.execPath" 2>/dev/null)
NODE_PREFIX := $(shell dirname $$(dirname "$(NODE_EXEC)") 2>/dev/null)
NODE_INC ?= $(NODE_PREFIX)/include/node

UNAME_S := $(shell uname -s)
BUILD_DIR := build
CORE_SRCS := \
	src/core/detmath.c \
	src/core/rng.c \
	src/core/grid.c \
	src/core/body.c \
	src/core/buffs.c \
	src/core/units.c \
	src/core/attack.c \
	src/core/hooks.c \
	src/core/displacement.c \
	src/core/fear.c \
	src/core/terrains.c \
	src/core/skills.c \
	src/core/professions.c \
	src/core/battle.c \
	src/core/sync_hash.c \
	src/core/pool.c \
	src/core/lobby.c \
	src/core/net_stack.c \
	src/core/match_pool.c \
	src/core/bot_engine.c \
	src/core/combat_wire.c \
	src/core/data_loader.c \
	src/core/content_core.c \
	src/core/content_dsl.c \
	src/core/content_enemies.c \
	src/core/content_enemies_full.c \
	src/core/content_rules.c \
	src/core/content_systems_full.c \
	src/core/content_tokens.c \
	src/core/content_kits.c \
	src/core/match_rules_ext.c \
	src/core/live_match.c \
	src/core/crypto_sha256.c \
	src/core/cluster_ops.c \
	src/core/versions.c \
	src/core/settings_val.c \
	src/core/persist_redis.c

KIT_SRCS := \
	src/core/kits/kits_shared.c \
	src/core/kits/kits_tier1_2.c \
	src/core/kits/kits_tier3_4.c \
	src/core/kits/kits_tier5.c \
	src/core/kits/kits_tier6.c \
	src/core/kits/kits_standin_ver.c \
	src/core/kits/kits_op_a.c \
	src/core/kits/kits_op_b.c \
	src/core/kits/kits_op_c.c \
	src/core/kits/kits_all.c

ifeq ($(UNAME_S),Linux)
  CORE_SRCS += src/core/ws_deflate.c src/core/epoll_server.c src/core/cluster_proxy.c
endif

WASM_CORE_SRCS := \
	src/core/detmath.c \
	src/core/rng.c \
	src/core/grid.c \
	src/core/body.c \
	src/core/buffs.c \
	src/core/units.c \
	src/core/attack.c \
	src/core/hooks.c \
	src/core/displacement.c \
	src/core/fear.c \
	src/core/terrains.c \
	src/core/skills.c \
	src/core/professions.c \
	src/core/battle.c \
	src/core/sync_hash.c \
	src/core/match_pool.c \
	src/core/combat_wire.c

RL_SRCS := src/core/rl_kernels.c

CORE_OBJS := $(patsubst src/core/%.c,$(BUILD_DIR)/core_%.o,$(CORE_SRCS)) \
             $(patsubst src/core/kits/%.c,$(BUILD_DIR)/core_%.o,$(KIT_SRCS))
RL_OBJS   := $(patsubst src/core/%.c,$(BUILD_DIR)/rl_%.o,$(RL_SRCS))

LIB_A  := $(BUILD_DIR)/libstronghold.a
LIB_SO := $(BUILD_DIR)/libstronghold.so
ADDON  := $(BUILD_DIR)/stronghold_engine.node
SERVER := $(BUILD_DIR)/stronghold_server
CTESTS := $(BUILD_DIR)/test_core $(BUILD_DIR)/test_pool $(BUILD_DIR)/test_lobby \
          $(BUILD_DIR)/test_net $(BUILD_DIR)/test_match_pool $(BUILD_DIR)/test_bot \
          $(BUILD_DIR)/test_wire $(BUILD_DIR)/test_hooks $(BUILD_DIR)/test_mechanics \
          $(BUILD_DIR)/test_skills $(BUILD_DIR)/test_data $(BUILD_DIR)/test_content_core \
          $(BUILD_DIR)/test_content_rules $(BUILD_DIR)/test_kits $(BUILD_DIR)/test_live_match \
          $(BUILD_DIR)/test_cluster $(BUILD_DIR)/test_persist $(BUILD_DIR)/test_match_rules \
          $(BUILD_DIR)/test_enemies_full $(BUILD_DIR)/test_systems_full \
          $(BUILD_DIR)/test_kits_shared $(BUILD_DIR)/test_kits_tier1_2 \
          $(BUILD_DIR)/test_kits_tier3_4 $(BUILD_DIR)/test_kits_tier5 \
          $(BUILD_DIR)/test_kits_tier6 $(BUILD_DIR)/test_kits_standin_ver \
          $(BUILD_DIR)/test_kits_op_a $(BUILD_DIR)/test_kits_op_b \
          $(BUILD_DIR)/test_kits_op_c $(BUILD_DIR)/test_golden_c $(BUILD_DIR)/test_golden_matches_c
ifeq ($(UNAME_S),Linux)
  CTESTS += $(BUILD_DIR)/test_server $(BUILD_DIR)/test_cluster_proxy
endif
CBENCHS := $(BUILD_DIR)/bench_throughput $(BUILD_DIR)/bench_lobby $(BUILD_DIR)/bench_net $(BUILD_DIR)/bench_bot
WASM   := $(BUILD_DIR)/stronghold_engine.wasm

.PHONY: all lib addon server ctest test bench wasm clean

all: $(LIB_A) $(LIB_SO) $(ADDON) $(SERVER) $(CTESTS) $(CBENCHS)

lib: $(LIB_A) $(LIB_SO)

addon: $(ADDON)

server: $(SERVER)

ctest: $(CTESTS)
	for t in $(CTESTS); do ./$$t; done

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/core_%.o: src/core/%.c include/stronghold/*.h | $(BUILD_DIR)
	$(CC) $(DET_FLAGS) -pthread -c $< -o $@

$(BUILD_DIR)/core_%.o: src/core/kits/%.c include/stronghold/*.h | $(BUILD_DIR)
	$(CC) $(DET_FLAGS) -pthread -c $< -o $@

$(BUILD_DIR)/rl_%.o: src/core/%.c include/stronghold/*.h | $(BUILD_DIR)
	$(CC) $(RL_SIMD_FLAGS) -c $< -o $@

$(LIB_A): $(CORE_OBJS) $(RL_OBJS)
	$(AR) rcs $@ $^

$(LIB_SO): $(CORE_OBJS) $(RL_OBJS)
	$(CC) -O3 -flto=auto -pthread -fno-semantic-interposition -Wl,-Bsymbolic -shared -o $@ $^ -lm -ldl

$(ADDON): src/bindings/napi/addon.c $(CORE_OBJS) $(RL_OBJS)
	@if [ ! -f "$(NODE_INC)/node_api.h" ]; then \
		echo "ERROR: node_api.h not found at $(NODE_INC)/node_api.h (pass NODE_INC=/path/to/include/node)"; \
		exit 1; \
	fi
	$(CC) $(DET_FLAGS) -pthread -Wl,-Bsymbolic -I"$(NODE_INC)" -DNAPI_VERSION=8 -shared -o $@ $< $(CORE_OBJS) $(RL_OBJS) -lm -ldl

$(SERVER): src/server_main.c $(LIB_A)
	$(CC) $(DET_FLAGS) -pthread $< $(LIB_A) -lm -ldl -o $@

$(BUILD_DIR)/test_%: test/c/test_%.c $(LIB_A)
	$(CC) $(DET_FLAGS) -pthread $< $(LIB_A) -lm -ldl -o $@

$(BUILD_DIR)/bench_%: test/bench/bench_%.c $(LIB_A)
	$(CC) $(DET_FLAGS) -pthread $< $(LIB_A) -lm -ldl -o $@

test: all
	for t in $(CTESTS); do ./$$t; done
	$(NODE) test/parity/run_parity.mjs
	PYTHONPATH=python $(PYTHON) test/parity/test_python.py

bench: all
	$(NODE) test/bench/bench_all.mjs

# Freestanding WASM target (uses emcc if available, else clang --target=wasm32)
wasm: | $(BUILD_DIR)
	@if command -v emcc >/dev/null 2>&1; then \
		emcc -std=c11 -O3 -ffp-contract=off -fno-fast-math -Iinclude \
			-sSTANDALONE_WASM=1 -sEXPORTED_MEMORY=1 --no-entry \
			$(WASM_CORE_SRCS) $(RL_SRCS) src/bindings/wasm/wasm_exports.c -o $(WASM); \
	elif command -v clang >/dev/null 2>&1 && command -v wasm-ld >/dev/null 2>&1; then \
		clang --target=wasm32 -std=c11 -O3 -ffp-contract=off -fno-fast-math -nostdlib \
			-Wl,--no-entry -Wl,--export-dynamic -Wl,--allow-undefined -Iinclude \
			$(WASM_CORE_SRCS) $(RL_SRCS) src/bindings/wasm/wasm_exports.c -o $(WASM); \
	else \
		echo "WASM toolchain (emcc or clang+wasm-ld) not installed on this host; C11 core is WASM-ready."; \
		exit 0; \
	fi

clean:
	rm -rf $(BUILD_DIR)
