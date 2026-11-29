"""Python ctypes + NumPy verification test for Stronghold-Engine-C."""

import math
import numpy as np
from stronghold_engine import StrongholdC, ShBattleConfig


def main() -> None:
    sh = StrongholdC()
    # Deterministic math checks
    assert sh.lib.sh_round_half_even(2.5) == 2.0
    assert sh.lib.sh_round_half_even(3.5) == 4.0
    assert sh.lib.sh_hypot(3.0, 4.0) == 5.0
    assert abs(sh.lib.sh_sin(0.5) - math.sin(0.5)) < 1e-15

    # Battle lifecycle from Python
    cfg = ShBattleConfig()
    sh.lib.sh_battle_config_default(cfg)
    b = sh.lib.sh_battle_create(cfg)
    assert b
    sh.lib.sh_battle_advance(b, 10)
    res = sh.lib.sh_battle_result(b)
    assert res.tick_count == 1  # auto-finishes with 0 enemies on tick 1
    assert res.reason == 1
    sh.lib.sh_battle_destroy(b)

    # Zero-copy NumPy AVX2/FMA SGEMM check
    rng = np.random.default_rng(42)
    A = rng.standard_normal((32, 192), dtype=np.float32)
    B = rng.standard_normal((128, 192), dtype=np.float32)
    bias = rng.standard_normal(128, dtype=np.float32)
    C = sh.sgemm_nt(A, B, bias)
    ref = A @ B.T + bias
    max_err = float(np.max(np.abs(C - ref)))
    assert max_err < 1e-4, f"max_err={max_err}"
    print(f"[test_python] ALL PYTHON CTYPES+NUMPY TESTS PASSED (cpu_features=0x{sh.cpu_features():x}, sgemm max_err={max_err:.2e})")


if __name__ == "__main__":
    main()
