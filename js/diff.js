// js/diff.js — Bit-exact Shadow/Diff harness comparing JS Stronghold-Protocol vs Pure C11 Engine

const F64 = new Float64Array(1);
const U64 = new BigUint64Array(F64.buffer);

export function f64Bits(x) {
  F64[0] = x;
  return U64[0];
}

export function sameF64Bits(a, b) {
  if (Number.isNaN(a) && Number.isNaN(b)) return true;
  return f64Bits(a) === f64Bits(b);
}

/**
 * Step a JS Battle and a C NativeBattle side-by-side and assert exact tick-by-tick stateHash parity.
 * Returns { ticks, finalHash, mismatches }.
 */
export function runShadowDiff(jsBattle, cBattle, jsStateHashFn, maxTicks = 5400) {
  const mismatches = [];
  let ticks = 0;
  while (ticks < maxTicks && (!jsBattle.finished || !cBattle.result().reason)) {
    const jsDoneBefore = jsBattle.finished;
    const cDoneBefore = cBattle.result().reason !== 0;
    if (jsDoneBefore && cDoneBefore) break;
    if (!jsDoneBefore) jsBattle.step();
    if (!cDoneBefore) cBattle.step();
    ticks++;
    const hJs = jsStateHashFn(jsBattle) >>> 0;
    const hC = cBattle.stateHash() >>> 0;
    if (hJs !== hC) {
      mismatches.push({
        tick: ticks,
        jsHash: hJs,
        cHash: hC,
        jsFinished: jsBattle.finished,
        cFinished: cBattle.result().reason !== 0,
        jsKilled: jsBattle.killed,
        cKilled: cBattle.result().killed,
        jsLeaked: jsBattle.leakedCount,
        cLeaked: cBattle.result().leakedCount,
      });
      if (mismatches.length >= 5) break;
    }
    if (jsBattle.finished && cBattle.result().reason !== 0) break;
  }
  return {
    ticks,
    finalHash: cBattle.stateHash() >>> 0,
    mismatches,
  };
}
