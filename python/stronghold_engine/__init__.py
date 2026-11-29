"""Zero-copy Python ctypes + NumPy binding for Stronghold-Engine-C (libstronghold.so).

Provides direct in-process access to the pure C11 deterministic simulation core and
AVX2/FMA RL inference kernels with zero Node.js IPC overhead.
"""

from __future__ import annotations

import ctypes
from pathlib import Path
from typing import Optional

try:
    import numpy as np
except ImportError:  # pragma: no cover
    np = None  # type: ignore


_DEFAULT_LIB = Path(__file__).resolve().parents[2] / "build" / "libstronghold.so"


class ShRect(ctypes.Structure):
    _fields_ = [
        ("r0", ctypes.c_int32),
        ("r1", ctypes.c_int32),
        ("c0", ctypes.c_int32),
        ("c1", ctypes.c_int32),
    ]


class ShBattleConfig(ctypes.Structure):
    _fields_ = [
        ("seed", ctypes.c_uint32),
        ("kind", ctypes.c_uint8),
        ("rect", ShRect),
        ("time_limit", ctypes.c_double),
        ("dp_init", ctypes.c_double),
        ("dp_per_sec", ctypes.c_double),
        ("dp_max", ctypes.c_double),
        ("start_op_cooldown", ctypes.c_double),
        ("auto_finish", ctypes.c_bool),
        ("row_bottom_up_deploy", ctypes.c_bool),
        ("has_shared_boss", ctypes.c_bool),
        ("shared_boss_hp", ctypes.c_double),
        ("shared_boss_max_hp", ctypes.c_double),
    ]


class ShBattleResult(ctypes.Structure):
    _fields_ = [
        ("time", ctypes.c_double),
        ("tick_count", ctypes.c_int32),
        ("reason", ctypes.c_uint8),
        ("killed", ctypes.c_int32),
        ("total", ctypes.c_int32),
        ("leaked_count", ctypes.c_int32),
        ("unspawned_count", ctypes.c_int32),
        ("state_hash", ctypes.c_uint32),
        ("rng_state", ctypes.c_uint32),
        ("total_ally_dmg", ctypes.c_double),
        ("total_ally_heal", ctypes.c_double),
        ("shared_boss_hp", ctypes.c_double),
    ]


class StrongholdC:
    """Thin ctypes wrapper around libstronghold.so."""

    def __init__(self, lib_path: Optional[str | Path] = None) -> None:
        path = Path(lib_path) if lib_path else _DEFAULT_LIB
        if not path.exists():
            raise FileNotFoundError(f"libstronghold.so not found at {path} (run `make all`)")
        self.lib = ctypes.CDLL(str(path))
        self._bind()

    def _bind(self) -> None:
        L = self.lib
        c_f64 = ctypes.c_double
        c_f32_p = ctypes.POINTER(ctypes.c_float)
        c_u8_p = ctypes.POINTER(ctypes.c_uint8)
        c_i32 = ctypes.c_int32
        c_u32 = ctypes.c_uint32

        L.sh_hypot.argtypes = [c_f64, c_f64]
        L.sh_hypot.restype = c_f64
        L.sh_round_half_even.argtypes = [c_f64]
        L.sh_round_half_even.restype = c_f64
        L.sh_powi.argtypes = [c_f64, c_i32]
        L.sh_powi.restype = c_f64
        L.sh_sin.argtypes = [c_f64]
        L.sh_sin.restype = c_f64
        L.sh_cos.argtypes = [c_f64]
        L.sh_cos.restype = c_f64
        L.sh_atan2.argtypes = [c_f64, c_f64]
        L.sh_atan2.restype = c_f64

        L.sh_rng_derive_seed.argtypes = [c_u32, ctypes.c_char_p, ctypes.c_size_t]
        L.sh_rng_derive_seed.restype = c_u32

        L.sh_mitigate.argtypes = [c_f64, c_i32, c_f64, c_f64, c_f64, c_f64, c_f64, c_f64, c_f64]
        L.sh_mitigate.restype = c_f64

        L.sh_battle_config_default.argtypes = [ctypes.POINTER(ShBattleConfig)]
        L.sh_battle_config_default.restype = None
        L.sh_battle_create.argtypes = [ctypes.POINTER(ShBattleConfig)]
        L.sh_battle_create.restype = ctypes.c_void_p
        L.sh_battle_destroy.argtypes = [ctypes.c_void_p]
        L.sh_battle_destroy.restype = None
        L.sh_battle_reset.argtypes = [ctypes.c_void_p, c_u32]
        L.sh_battle_reset.restype = None
        L.sh_battle_advance.argtypes = [ctypes.c_void_p, c_i32]
        L.sh_battle_advance.restype = c_i32
        L.sh_battle_result.argtypes = [ctypes.c_void_p]
        L.sh_battle_result.restype = ShBattleResult
        L.sh_state_hash.argtypes = [ctypes.c_void_p]
        L.sh_state_hash.restype = c_u32
        L.sh_wire_emit_snap.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t]
        L.sh_wire_emit_snap.restype = ctypes.c_size_t
        L.sh_wire_emit_sync.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t]
        L.sh_wire_emit_sync.restype = ctypes.c_size_t

        L.sh_pool_create.argtypes = [c_i32]
        L.sh_pool_create.restype = ctypes.c_void_p
        L.sh_pool_destroy.argtypes = [ctypes.c_void_p]
        L.sh_pool_destroy.restype = None
        L.sh_pool_threads.argtypes = [ctypes.c_void_p]
        L.sh_pool_threads.restype = c_i32
        L.sh_pool_numa_nodes.argtypes = [ctypes.c_void_p]
        L.sh_pool_numa_nodes.restype = c_i32
        L.sh_ws_mask_inplace.argtypes = [c_u8_p, ctypes.c_size_t, c_u32]
        L.sh_ws_mask_inplace.restype = None
        L.sh_utf8_valid.argtypes = [c_u8_p, ctypes.c_size_t]
        L.sh_utf8_valid.restype = ctypes.c_bool
        L.sh_pool_step_batch.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p), c_i32, c_i32]
        L.sh_pool_step_batch.restype = None
        L.sh_pool_run_batch.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_void_p),
            c_i32,
            c_f64,
            ctypes.POINTER(ShBattleResult),
        ]
        L.sh_pool_run_batch.restype = None

        L.sh_rl_cpu_features.argtypes = []
        L.sh_rl_cpu_features.restype = c_u32
        L.sh_rl_sgemm_nt.argtypes = [c_f32_p, c_f32_p, c_f32_p, c_f32_p, c_i32, c_i32, c_i32]
        L.sh_rl_sgemm_nt.restype = None
        L.sh_rl_layernorm.argtypes = [c_f32_p, c_f32_p, c_f32_p, c_f32_p, c_i32, c_i32, ctypes.c_float]
        L.sh_rl_layernorm.restype = None
        L.sh_rl_gelu_inplace.argtypes = [c_f32_p, c_i32]
        L.sh_rl_gelu_inplace.restype = None
        L.sh_rl_mhsa_f32.argtypes = [c_f32_p, c_u8_p, c_f32_p, c_f32_p, c_i32, c_i32, c_i32]
        L.sh_rl_mhsa_f32.restype = None

    def cpu_features(self) -> int:
        return int(self.lib.sh_rl_cpu_features())

    def sgemm_nt(self, a: "np.ndarray", b: "np.ndarray", bias: Optional["np.ndarray"] = None,
                 out: Optional["np.ndarray"] = None) -> "np.ndarray":
        """Zero-copy C[M, N] = A[M, K] @ B[N, K]^T + bias[N] on contiguous float32 NumPy arrays."""
        if np is None:
            raise RuntimeError("NumPy is required for sgemm_nt")
        a = np.ascontiguousarray(a, dtype=np.float32)
        b = np.ascontiguousarray(b, dtype=np.float32)
        M, K = a.shape
        N, K2 = b.shape
        if K != K2:
            raise ValueError(f"Inner dim mismatch: {K} != {K2}")
        if out is None:
            out = np.empty((M, N), dtype=np.float32)
        else:
            out = np.ascontiguousarray(out, dtype=np.float32)
        bias_ptr = ctypes.POINTER(ctypes.c_float)()
        if bias is not None:
            bias = np.ascontiguousarray(bias, dtype=np.float32)
            bias_ptr = bias.ctypes.data_as(ctypes.POINTER(ctypes.c_float))
        self.lib.sh_rl_sgemm_nt(
            a.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
            b.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
            bias_ptr,
            out.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
            M, N, K,
        )
        return out
