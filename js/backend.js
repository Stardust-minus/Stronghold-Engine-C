// js/backend.js — Plug-and-play JS / C / Diff backend switch for Stronghold Protocol & RL
// Set SP_ENGINE_BACKEND=js | c | diff (or pass { mode } to createBackend).

import { loadNative, nativeLoadError } from './native.js';
import { pathToFileURL } from 'node:url';
import { resolve } from 'node:path';

export const DIR_CODE = Object.freeze({ UP: 0, RIGHT: 1, DOWN: 2, LEFT: 3 });
export const DMG_TYPE_CODE = Object.freeze({ phys: 0, arts: 1, true: 2, elemental: 3, heal: 4 });
export const HEIGHT_CODE = Object.freeze({ LOW: 0, HIGH: 1 });
export const BUILD_CODE = Object.freeze({ NONE: 0, MELEE: 1, RANGED: 2, ALL: 3 });
export const PASS_CODE = Object.freeze({ NONE: 0, FLY: 1, ALL: 2 });
export const TERRAIN_CODE = Object.freeze({
  none: 0, mire: 1, smog: 2, deepsea: 3, infection: 4, speedup: 5, duelGrass: 6,
});
export const SPECIAL_CODE = Object.freeze({ none: 0, start: 1, end: 2, telin: 3, telout: 4 });
export const PRIO_CODE = Object.freeze({
  none: 0, fly: 1, lowDef: 2, highDef: 3, ranged: 4, lowestHp: 5, highestHp: 6,
  lowestHpRatio: 7, highestAtk: 8, boss: 9, elite: 10, notBurst: 11, ground: 12,
  heaviest: 13, nearest: 14, farthest: 15,
});

const REASON_NAME = ['none', 'cleared', 'timeout', 'forced'];

/** Resolve requested backend mode from explicit option or SP_ENGINE_BACKEND env var. */
export function resolveMode(mode, env = process.env) {
  const raw = String(mode ?? env.SP_ENGINE_BACKEND ?? 'c').trim().toLowerCase();
  if (raw === 'js' || raw === 'c' || raw === 'diff' || raw === 'auto') return raw;
  throw new Error(`Invalid SP_ENGINE_BACKEND=${raw}; expected js | c | diff | auto`);
}

/** Thin JS-compatible wrapper around a native ShBattle external handle. */
export class NativeBattle {
  constructor(native, spec = {}) {
    this._n = native;
    this._h = native.battleCreate({
      seed: spec.seed ?? 1,
      kind: spec.kindCode ?? 0,
      r0: spec.rect?.r0 ?? 9,
      r1: spec.rect?.r1 ?? 12,
      c0: spec.rect?.c0 ?? 0,
      c1: spec.rect?.c1 ?? 10,
      timeLimit: spec.timeLimit ?? 180,
      dpInit: spec.dpInit ?? 10,
      dpPerSec: spec.dpPerSec ?? 1,
      dpMax: spec.dpMax ?? 99,
      startOpCooldown: spec.startOpCooldown ?? 3,
      autoFinish: spec.autoFinish ?? true,
      rowBottomUp: spec.rowBottomUp ?? false,
      hasSharedBoss: spec.hasSharedBoss ?? false,
      sharedBossHp: spec.sharedBossHp ?? 0,
      sharedBossMaxHp: spec.sharedBossMaxHp ?? 0,
    });
    if (Array.isArray(spec.rows)) native.battleLoadRows(this._h, spec.rows);
    if (Array.isArray(spec.tiles)) {
      for (const t of spec.tiles) {
        native.battleSetTile(
          this._h, t.r, t.c,
          HEIGHT_CODE[t.height] ?? 0,
          BUILD_CODE[t.build] ?? 0,
          PASS_CODE[t.pass] ?? 2,
          TERRAIN_CODE[t.terrain] ?? 0,
          SPECIAL_CODE[t.special] ?? 0,
        );
      }
    }
    if (Array.isArray(spec.obstacles)) {
      for (const ob of spec.obstacles) native.battleSetObstacle(this._h, ob.r, ob.c, true, ob.kind === 'crate');
    }
    if (Array.isArray(spec.players)) {
      for (const p of spec.players) {
        native.battleAddPlayer(this._h, p.id ?? 0, p.colOffset ?? 0, !!p.mirror, !!p.coordsField);
      }
    }
    if (Array.isArray(spec.allies)) {
      for (const a of spec.allies) this.addAlly(a);
    }
    if (Array.isArray(spec.spawns)) {
      for (const s of spec.spawns) this.addSpawn(s);
    }
  }

  addAlly(a) {
    return this._n.battleAddAlly(this._h, {
      ...a,
      dir: typeof a.dir === 'string' ? (DIR_CODE[a.dir] ?? 1) : (a.dir ?? 1),
      profile: a.profile ? {
        ...a.profile,
        dmgType: typeof a.profile.dmgType === 'string' ? (DMG_TYPE_CODE[a.profile.dmgType] ?? 0) : (a.profile.dmgType ?? 0),
        priority: typeof a.profile.priority === 'string' ? (PRIO_CODE[a.profile.priority] ?? 0) : (a.profile.priority ?? 0),
      } : undefined,
    });
  }

  addSpawn(s) {
    return this._n.battleAddSpawn(this._h, {
      ...s,
      motion: s.motion === 'FLY' || s.motion === 1 ? 1 : 0,
      profile: s.profile ? {
        ...s.profile,
        dmgType: typeof s.profile.dmgType === 'string' ? (DMG_TYPE_CODE[s.profile.dmgType] ?? 0) : (s.profile.dmgType ?? 0),
      } : undefined,
    });
  }

  start() { this._n.battleStart(this._h); }
  step() { return this._n.battleStep(this._h); }
  advance(ticks) { return this._n.battleAdvance(this._h, ticks); }
  stateHash() { return this._n.battleStateHash(this._h); }

  runToEnd(maxSeconds = 3600) {
    const r = this._n.battleRunToEnd(this._h, maxSeconds);
    return { ...r, reasonName: REASON_NAME[r.reason] ?? 'none' };
  }

  result() {
    const r = this._n.battleResult(this._h);
    return { ...r, reasonName: REASON_NAME[r.reason] ?? 'none' };
  }
}

/** Thin JS-compatible wrapper around a native ShGrid external handle. */
export class NativeGrid {
  constructor(native, stage, rect) {
    this._n = native;
    this.rect = rect;
    this._h = native.gridCreate(rect.r0, rect.r1, rect.c0, rect.c1);
    if (stage && Array.isArray(stage.tiles)) {
      for (let r = 0; r < 19; r++) {
        for (let c = 0; c < 21; c++) {
          const t = stage.tiles[r * 21 + c];
          if (!t) continue;
          native.gridSetTile(
            this._h, r, c,
            HEIGHT_CODE[t.height] ?? 0,
            BUILD_CODE[t.build] ?? 0,
            PASS_CODE[t.pass] ?? 2,
            TERRAIN_CODE[t.terrain ?? 'none'] ?? 0,
            SPECIAL_CODE[t.special ?? 'none'] ?? 0,
          );
        }
      }
      native.gridFinalize(this._h);
    }
  }

  setObstacle(r, c, on, kind = 'block') {
    this._n.gridSetObstacle(this._h, r, c, !!on, kind === 'crate');
  }

  waypoints(sr, sc, er, ec, { allowDiagonal = true, ignoreObstacles = false } = {}) {
    return this._n.gridWaypoints(this._h, sr, sc, er, ec, allowDiagonal, ignoreObstacles);
  }

  findPath(sr, sc, er, ec, { ignoreObstacles = false } = {}) {
    return this._n.gridFindPath(this._h, sr, sc, er, ec, ignoreObstacles);
  }

  fieldLength(er, ec, k, { allowDiagonal = true, ignoreObstacles = false } = {}) {
    return this._n.gridFieldLength(this._h, er, ec, k, allowDiagonal, ignoreObstacles);
  }

  straightClear(x, y, p) {
    return this._n.gridStraightClear(this._h, x, y, p.y, p.x);
  }
}

/**
 * Create a plug-and-play Stronghold compute backend.
 * @param {{ mode?: 'js'|'c'|'diff'|'auto', spRoot?: string, strict?: boolean }} [opts]
 */
export async function createBackend(opts = {}) {
  const requested = resolveMode(opts.mode);
  const native = loadNative();

  let active = requested;
  if (requested === 'auto') active = native ? 'c' : 'js';
  if ((active === 'c' || active === 'diff') && !native) {
    if (opts.strict) throw nativeLoadError() || new Error('Native C backend unavailable');
    active = 'js';
  }

  let jsMods = null;
  if ((active === 'js' || active === 'diff') && opts.spRoot) {
    const root = resolve(opts.spRoot);
    const imp = (rel) => import(pathToFileURL(resolve(root, rel)).href);
    const [detmath, rng, grid, calc, syncHash, battle] = await Promise.all([
      imp('server/sim/detmath.js'),
      imp('server/sim/rng.js'),
      imp('server/sim/grid.js'),
      imp('server/sim/attack/calculation.js'),
      imp('server/sim/syncHash.js'),
      imp('server/sim/Battle.js'),
    ]);
    jsMods = { detmath, rng, grid, calc, syncHash, battle };
  }

  if (active === 'c') {
    return {
      mode: 'c',
      native,
      detmath: {
        hypot: native.hypot,
        roundHalfEven: native.roundHalfEven,
        powi: native.powi,
        sin: native.sin,
        cos: native.cos,
        atan2: native.atan2,
      },
      rng: {
        deriveSeed: native.rngDeriveSeed,
        stepBatch: native.rngStepBatch,
      },
      mitigate: (amount, type, target, ign = {}) => native.mitigate(
        amount,
        DMG_TYPE_CODE[type] ?? 0,
        target.def ?? 0,
        target.res ?? 0,
        ign.defIgnoreFlat ?? 0,
        ign.defIgnorePct ?? 0,
        ign.resIgnoreFlat ?? 0,
        ign.resIgnorePct ?? 0,
        ign.elementalRes ?? 0,
      ),
      createGrid: (stage, rect) => new NativeGrid(native, stage, rect),
      createBattle: (spec) => new NativeBattle(native, spec),
      rl: {
        cpuFeatures: native.rlCpuFeatures,
        sgemmNT: native.rlSgemmNT,
        layerNorm: native.rlLayerNorm,
        geluInplace: native.rlGeluInplace,
      },
    };
  }

  return {
    mode: active,
    native: active === 'diff' ? native : null,
    js: jsMods,
    detmath: jsMods?.detmath ?? null,
    rng: jsMods?.rng ?? null,
    mitigate: jsMods?.calc?.mitigate ?? null,
    createGrid: jsMods ? (stage, rect) => new jsMods.grid.Grid(stage, rect) : null,
    createBattle: active === 'diff'
      ? (spec) => ({ c: new NativeBattle(native, spec), jsSpec: spec })
      : null,
    rl: native ? {
      cpuFeatures: native.rlCpuFeatures,
      sgemmNT: native.rlSgemmNT,
      layerNorm: native.rlLayerNorm,
      geluInplace: native.rlGeluInplace,
    } : null,
  };
}
