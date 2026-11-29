#!/usr/bin/env node
// test/bench/bench_all.mjs — Pinned-CPU Head-to-Head Benchmark: JS vs Pure C23 Engine

import { performance } from 'node:perf_hooks';
import { readFileSync } from 'node:fs';
import { resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { createBackend } from '../../js/index.js';

const __dirname = dirname(fileURLToPath(import.meta.url));
const SP_ROOT = process.env.SP_ROOT || resolve(__dirname, '../../../Stronghold-Protocol');
const cBack = await createBackend({ mode: 'c', strict: true });
const jsBack = await createBackend({ mode: 'js', spRoot: SP_ROOT });
const { grid: jsGridMod, battle: jsBattleMod } = jsBack.js;

function bench(name, fnJs, fnC, warmup = 2, iters = 5) {
  for (let i = 0; i < warmup; i++) { fnJs(); fnC(); }
  let tJs = 0, tC = 0;
  for (let i = 0; i < iters; i++) {
    const a0 = performance.now(); fnJs(); tJs += performance.now() - a0;
    const b0 = performance.now(); fnC();  tC += performance.now() - b0;
  }
  const avgJs = tJs / iters, avgC = tC / iters;
  console.log(
    `${name.padEnd(38)} | JS: ${avgJs.toFixed(2).padStart(8)} ms | C23: ${avgC.toFixed(2).padStart(8)} ms | Speedup: ${(avgJs / avgC).toFixed(2)}x`
  );
}

console.log('=== Stronghold-Engine-C Head-to-Head Benchmarks (JS vs Pure C23) ===');

// 1. Grid SPFA FlowField Rebuild (every official stage x obstacle mutations)
{
  const stagesRaw = JSON.parse(readFileSync(resolve(SP_ROOT, 'data/stages.json'), 'utf8'));
  const stages = (Array.isArray(stagesRaw) ? stagesRaw : Object.values(stagesRaw)).filter(s => s && Array.isArray(s.rows));
  const rect = { r0: 9, r1: 12, c0: 0, c1: 20 };
  const jsGrids = stages.map(s => new jsGridMod.Grid(s, rect));
  const cGrids = jsGrids.map(g => cBack.createGrid(g, rect));

  bench('1. Grid SPFA FlowField (all stages)', () => {
    for (let rep = 0; rep < 20; rep++) {
      for (const g of jsGrids) {
        g.setObstacle(10, 5, (rep & 1) === 0, 'crate');
        g.flowField(9, 2);
      }
    }
  }, () => {
    for (let rep = 0; rep < 20; rep++) {
      for (const g of cGrids) {
        g.setObstacle(10, 5, (rep & 1) === 0, 'crate');
        g.fieldLength(9, 2, 9 * 21 + 10);
      }
    }
  });
}

// 2. Full Combat Battle Simulation (48 battles x full wave clear)
{
  const rows = [
    'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX',
    'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX',
    'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX',
    'XXErrrrrrrSXXXXXXXXXX', 'XXrrrrrrrrSXXXXXXXXXX', 'XXrrrrrrrrSXXXXXXXXXX',
    'XXrrrrrrrrSXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX',
    'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX',
    'XXXXXXXXXXXXXXXXXXXXX',
  ];
  const rect = { r0: 9, r1: 12, c0: 0, c1: 10 };
  const rawData = {
    stages: { bench_stage: { id: 'bench_stage', rows } },
    chess: {
      op_guard: {
        id: 'op_guard', name: 'Guard', profession: 'WARRIOR', subProfession: 'fighter',
        position: 'MELEE', dmgType: 'phys', rangeGrid: [[0, 0], [0, 1]],
        stats: { maxHp: 3500, atk: 380, def: 280, res: 10, aspd: 100, bat: 1.0, blockCnt: 3, cost: 12, respawnTime: 15 },
      },
      op_sniper: {
        id: 'op_sniper', name: 'Sniper', profession: 'SNIPER', subProfession: 'fastshot',
        position: 'RANGED', dmgType: 'phys', rangeGrid: [[0, 0], [0, 1], [0, 2], [0, 3], [1, 1], [1, 2], [-1, 1], [-1, 2]],
        stats: { maxHp: 1400, atk: 340, def: 100, res: 0, aspd: 100, bat: 1.0, blockCnt: 1, cost: 11, respawnTime: 15 },
      },
    },
    enemies: {
      en_grunt: {
        id: 'en_grunt', name: 'Grunt', motion: 'WALK', applyWay: 'MELEE', dmgType: 'phys',
        stats: { maxHp: 2400, atk: 160, def: 90, res: 0, aspd: 100, bat: 1.5, moveSpeed: 0.9, massLevel: 1 },
      },
    },
    tokens: {}, items: {}, bonds: {}, bands: {}, garrisons: {}, config: {},
  };

  const N_BATTLES = 32;
  const N_ENEMIES = 24;

  bench('2. Full Battle Sim (32x 24-enemy)', () => {
    let ticks = 0;
    for (let s = 0; s < N_BATTLES; s++) {
      const b = new jsBattleMod.Battle({
        seed: 1000 + s, stage: { id: 'bench_stage', rows }, rect, data: rawData,
        kind: 'normal', timeLimit: 90, recordEvents: false, installContent: false,
        players: [{
          playerId: 'p0',
          units: [
            { chessId: 'op_guard', row: 9, col: 5, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_guard', row: 10, col: 5, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_sniper', row: 10, col: 4, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_sniper', row: 11, col: 4, dir: 'RIGHT', level: 1, noSkill: true },
          ],
        }],
        spawns: Array.from({ length: N_ENEMIES }, (_, i) => ({
          time: 0.2 + i * 0.6, enemyKey: 'en_grunt', ownerPlayerId: 'p0',
          route: { motion: 'WALK', start: [9 + (i % 3), 10], end: [9, 2], allowDiagonal: true },
        })),
      });
      b.runToEnd(90);
      ticks += b.tickCount;
    }
    return ticks;
  }, () => {
    let ticks = 0;
    for (let s = 0; s < N_BATTLES; s++) {
      const b = cBack.createBattle({
        seed: 1000 + s, rect, rows, timeLimit: 90,
        players: [{ id: 0, colOffset: 0, mirror: false, coordsField: false }],
        allies: [
          { playerIdx: 0, r: 9, c: 5, dir: 'RIGHT', ground: true, base: { maxHp: 3500, atk: 380, def: 280, res: 10, aspd: 100, bat: 1.0, blockCnt: 3, cost: 12, respawnTime: 15 }, profile: { dmgType: 'phys', maxTargets: 1 }, range: [[0, 0], [0, 1]] },
          { playerIdx: 0, r: 10, c: 5, dir: 'RIGHT', ground: true, base: { maxHp: 3500, atk: 380, def: 280, res: 10, aspd: 100, bat: 1.0, blockCnt: 3, cost: 12, respawnTime: 15 }, profile: { dmgType: 'phys', maxTargets: 1 }, range: [[0, 0], [0, 1]] },
          { playerIdx: 0, r: 10, c: 4, dir: 'RIGHT', ground: true, base: { maxHp: 1400, atk: 340, def: 100, res: 0, aspd: 100, bat: 1.0, blockCnt: 1, cost: 11, respawnTime: 15 }, profile: { dmgType: 'phys', ranged: true, canHitFly: true, priority: 'fly', maxTargets: 1, projectileSpeed: 14 }, range: [[0, 0], [0, 1], [0, 2], [0, 3], [1, 1], [1, 2], [-1, 1], [-1, 2]] },
          { playerIdx: 0, r: 11, c: 4, dir: 'RIGHT', ground: true, base: { maxHp: 1400, atk: 340, def: 100, res: 0, aspd: 100, bat: 1.0, blockCnt: 1, cost: 11, respawnTime: 15 }, profile: { dmgType: 'phys', ranged: true, canHitFly: true, priority: 'fly', maxTargets: 1, projectileSpeed: 14 }, range: [[0, 0], [0, 1], [0, 2], [0, 3], [1, 1], [1, 2], [-1, 1], [-1, 2]] },
        ],
        spawns: Array.from({ length: N_ENEMIES }, (_, i) => ({
          time: 0.2 + i * 0.6, playerIdx: 0, x: 10, y: 9 + (i % 3), motion: 'WALK', precounted: true,
          base: { maxHp: 2400, atk: 160, def: 90, res: 0, aspd: 100, bat: 1.5, moveSpeed: 0.9, massLevel: 1 },
          profile: { dmgType: 'phys', maxTargets: 1 },
          legs: [{ type: 0, r: 9, c: 2 }],
        })),
      });
      const r = b.runToEnd(90);
      ticks += r.tickCount;
    }
    return ticks;
  });

  // 2b. Heavy Late-Game Wave (16x 60-enemy, 8-ally multi-lane)
  const N_HEAVY_BATTLES = 16;
  const N_HEAVY_ENEMIES = 60;
  bench('2b. Heavy Wave (16x 60-enemy, 8-ally)', () => {
    let ticks = 0;
    for (let s = 0; s < N_HEAVY_BATTLES; s++) {
      const b = new jsBattleMod.Battle({
        seed: 2000 + s, stage: { id: 'bench_stage', rows }, rect, data: rawData,
        kind: 'normal', timeLimit: 120, recordEvents: false, installContent: false,
        players: [{
          playerId: 'p0',
          units: [
            { chessId: 'op_guard', row: 9, col: 5, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_guard', row: 10, col: 5, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_guard', row: 11, col: 5, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_guard', row: 12, col: 5, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_sniper', row: 9, col: 4, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_sniper', row: 10, col: 4, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_sniper', row: 11, col: 4, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_sniper', row: 12, col: 4, dir: 'RIGHT', level: 1, noSkill: true },
          ],
        }],
        spawns: Array.from({ length: N_HEAVY_ENEMIES }, (_, i) => ({
          time: 0.1 + i * 0.35, enemyKey: 'en_grunt', ownerPlayerId: 'p0',
          route: { motion: 'WALK', start: [9 + (i % 4), 10], end: [9, 2], allowDiagonal: true },
        })),
      });
      b.runToEnd(120);
      ticks += b.tickCount;
    }
    return ticks;
  }, () => {
    let ticks = 0;
    for (let s = 0; s < N_HEAVY_BATTLES; s++) {
      const b = cBack.createBattle({
        seed: 2000 + s, rect, rows, timeLimit: 120,
        players: [{ id: 0, colOffset: 0, mirror: false, coordsField: false }],
        allies: [
          { playerIdx: 0, r: 9, c: 5, dir: 'RIGHT', ground: true, base: { maxHp: 3500, atk: 380, def: 280, res: 10, aspd: 100, bat: 1.0, blockCnt: 3, cost: 12, respawnTime: 15 }, profile: { dmgType: 'phys', maxTargets: 1 }, range: [[0, 0], [0, 1]] },
          { playerIdx: 0, r: 10, c: 5, dir: 'RIGHT', ground: true, base: { maxHp: 3500, atk: 380, def: 280, res: 10, aspd: 100, bat: 1.0, blockCnt: 3, cost: 12, respawnTime: 15 }, profile: { dmgType: 'phys', maxTargets: 1 }, range: [[0, 0], [0, 1]] },
          { playerIdx: 0, r: 11, c: 5, dir: 'RIGHT', ground: true, base: { maxHp: 3500, atk: 380, def: 280, res: 10, aspd: 100, bat: 1.0, blockCnt: 3, cost: 12, respawnTime: 15 }, profile: { dmgType: 'phys', maxTargets: 1 }, range: [[0, 0], [0, 1]] },
          { playerIdx: 0, r: 12, c: 5, dir: 'RIGHT', ground: true, base: { maxHp: 3500, atk: 380, def: 280, res: 10, aspd: 100, bat: 1.0, blockCnt: 3, cost: 12, respawnTime: 15 }, profile: { dmgType: 'phys', maxTargets: 1 }, range: [[0, 0], [0, 1]] },
          { playerIdx: 0, r: 9, c: 4, dir: 'RIGHT', ground: true, base: { maxHp: 1400, atk: 340, def: 100, res: 0, aspd: 100, bat: 1.0, blockCnt: 1, cost: 11, respawnTime: 15 }, profile: { dmgType: 'phys', ranged: true, canHitFly: true, priority: 'fly', maxTargets: 1, projectileSpeed: 14 }, range: [[0, 0], [0, 1], [0, 2], [0, 3], [1, 1], [1, 2], [-1, 1], [-1, 2]] },
          { playerIdx: 0, r: 10, c: 4, dir: 'RIGHT', ground: true, base: { maxHp: 1400, atk: 340, def: 100, res: 0, aspd: 100, bat: 1.0, blockCnt: 1, cost: 11, respawnTime: 15 }, profile: { dmgType: 'phys', ranged: true, canHitFly: true, priority: 'fly', maxTargets: 1, projectileSpeed: 14 }, range: [[0, 0], [0, 1], [0, 2], [0, 3], [1, 1], [1, 2], [-1, 1], [-1, 2]] },
          { playerIdx: 0, r: 11, c: 4, dir: 'RIGHT', ground: true, base: { maxHp: 1400, atk: 340, def: 100, res: 0, aspd: 100, bat: 1.0, blockCnt: 1, cost: 11, respawnTime: 15 }, profile: { dmgType: 'phys', ranged: true, canHitFly: true, priority: 'fly', maxTargets: 1, projectileSpeed: 14 }, range: [[0, 0], [0, 1], [0, 2], [0, 3], [1, 1], [1, 2], [-1, 1], [-1, 2]] },
          { playerIdx: 0, r: 12, c: 4, dir: 'RIGHT', ground: true, base: { maxHp: 1400, atk: 340, def: 100, res: 0, aspd: 100, bat: 1.0, blockCnt: 1, cost: 11, respawnTime: 15 }, profile: { dmgType: 'phys', ranged: true, canHitFly: true, priority: 'fly', maxTargets: 1, projectileSpeed: 14 }, range: [[0, 0], [0, 1], [0, 2], [0, 3], [1, 1], [1, 2], [-1, 1], [-1, 2]] },
        ],
        spawns: Array.from({ length: N_HEAVY_ENEMIES }, (_, i) => ({
          time: 0.1 + i * 0.35, playerIdx: 0, x: 10, y: 9 + (i % 4), motion: 'WALK', precounted: true,
          base: { maxHp: 2400, atk: 160, def: 90, res: 0, aspd: 100, bat: 1.5, moveSpeed: 0.9, massLevel: 1 },
          profile: { dmgType: 'phys', maxTargets: 1 },
          legs: [{ type: 0, r: 9, c: 2 }],
        })),
      });
      const r = b.runToEnd(120);
      ticks += r.tickCount;
    }
    return ticks;
  });
}

// 3. RL Policy Transformer Linear Layer SGEMM (T=48, K=192 -> N=576, 500 calls)
{
  const M = 48, K = 192, N = 576;
  const A = new Float32Array(M * K).fill(0.1);
  const B = new Float32Array(N * K).fill(0.05);
  const bias = new Float32Array(N).fill(0.01);
  const C = new Float32Array(M * N);
  bench('3. RL SGEMM 48x192x576 (x200)', () => {
    for (let rep = 0; rep < 200; rep++) {
      for (let i = 0; i < M; i++) {
        const ai = i * K, ci = i * N;
        for (let j = 0; j < N; j++) {
          const bj = j * K;
          let s = bias[j];
          for (let k = 0; k < K; k++) s += A[ai + k] * B[bj + k];
          C[ci + j] = s;
        }
      }
    }
  }, () => {
    for (let rep = 0; rep < 200; rep++) {
      cBack.rl.sgemmNT(A, B, bias, C, M, N, K);
    }
  });
}
