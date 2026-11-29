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

/* Reusable zero-allocation scratch buffers for single-call packed N-API battle creation */
let packI32 = new Int32Array(4096);
let packF64 = new Float64Array(4096);
let packIi = 0;
let packFi = 0;
const rowsCache = new WeakMap();

function ensurePackCap(needI32, needF64) {
  if (needI32 > packI32.length) {
    let n = packI32.length;
    while (n < needI32) n *= 2;
    const next = new Int32Array(n);
    next.set(packI32);
    packI32 = next;
  }
  if (needF64 > packF64.length) {
    let n = packF64.length;
    while (n < needF64) n *= 2;
    const next = new Float64Array(n);
    next.set(packF64);
    packF64 = next;
  }
}

function encodeRows(rows) {
  let u8 = rowsCache.get(rows);
  if (u8) return u8;
  u8 = new Uint8Array(19 * 21);
  u8.fill(88); // 'X'
  const rlen = rows.length < 19 ? rows.length : 19;
  for (let r = 0; r < rlen; r++) {
    const s = rows[r];
    if (!s) continue;
    const clen = s.length < 21 ? s.length : 21;
    const off = r * 21;
    for (let c = 0; c < clen; c++) u8[off + c] = s.charCodeAt(c);
  }
  rowsCache.set(rows, u8);
  return u8;
}

function packBase(b) {
  let ii = packIi, fi = packFi;
  packI32[ii++] = b.immunities ?? 0;
  packI32[ii++] = b.meleeApply ? 1 : 0;
  packI32[ii++] = b.rank ?? 0;
  packF64[fi++] = b.maxHp ?? 1000;
  packF64[fi++] = b.atk ?? 100;
  packF64[fi++] = b.def ?? 0;
  packF64[fi++] = b.res ?? 0;
  packF64[fi++] = b.aspd ?? 100;
  packF64[fi++] = b.bat ?? 1;
  packF64[fi++] = b.blockCnt ?? 0;
  packF64[fi++] = b.moveSpeed ?? 0;
  packF64[fi++] = b.spRecovery ?? 1;
  packF64[fi++] = b.tauntLevel ?? 0;
  packF64[fi++] = b.massLevel ?? 0;
  packF64[fi++] = b.hpRecoveryPerSec ?? 0;
  packF64[fi++] = b.cost ?? 10;
  packF64[fi++] = b.respawnTime ?? 15;
  packF64[fi++] = b.rangeRadius ?? 0;
  packF64[fi++] = b.epDamageResistance ?? 0;
  packF64[fi++] = b.attackWindup ?? 0;
  packF64[fi++] = b.attackClip ?? 0;
  packIi = ii;
  packFi = fi;
}

function packProfile(p) {
  let ii = packIi, fi = packFi;
  const dt = p.dmgType;
  const pr = p.priority;
  packI32[ii++] = typeof dt === 'string' ? (DMG_TYPE_CODE[dt] ?? 0) : (dt ?? 0);
  packI32[ii++] = typeof pr === 'string' ? (PRIO_CODE[pr] ?? 0) : (pr ?? 0);
  let bm = 0;
  if (p.ranged) bm |= 1;
  if (p.canHitFly) bm |= 2;
  if (p.groundOnly) bm |= 4;
  if (p.hitSleep) bm |= 8;
  if (p.blockFree) bm |= 16;
  if (p.noAttack) bm |= 32;
  if (p.noAttackUnlessSkill) bm |= 64;
  if (p.allInRange) bm |= 128;
  if (p.rangeAoe) bm |= 256;
  if (p.isHeal) bm |= 512;
  if (p.healAll) bm |= 1024;
  if (p.noStopMove) bm |= 2048;
  packI32[ii++] = bm;
  packI32[ii++] = p.maxTargets ?? 1;
  packI32[ii++] = p.multiHit ?? 1;
  packI32[ii++] = p.elemId ?? -1;
  packF64[fi++] = p.dmgMul ?? 1;
  packF64[fi++] = p.splashRadius ?? 0;
  packF64[fi++] = p.splashMul ?? 1;
  packF64[fi++] = p.projectileSpeed ?? 0;
  packF64[fi++] = p.defIgnoreFlat ?? 0;
  packF64[fi++] = p.defIgnorePct ?? 0;
  packF64[fi++] = p.resIgnoreFlat ?? 0;
  packF64[fi++] = p.resIgnorePct ?? 0;
  packF64[fi++] = p.elemRatio ?? 0;
  packIi = ii;
  packFi = fi;
}

function createPackedHandle(native, spec) {
  const tiles = Array.isArray(spec.tiles) ? spec.tiles : null;
  const obstacles = Array.isArray(spec.obstacles) ? spec.obstacles : null;
  const players = Array.isArray(spec.players) ? spec.players : null;
  const allies = Array.isArray(spec.allies) ? spec.allies : null;
  const spawns = Array.isArray(spec.spawns) ? spec.spawns : null;
  const rows = Array.isArray(spec.rows) ? spec.rows : null;

  const nTiles = tiles ? tiles.length : 0;
  const nObs = obstacles ? obstacles.length : 0;
  const nPlayers = players ? players.length : 0;
  const nAllies = allies ? allies.length : 0;
  const nSpawns = spawns ? spawns.length : 0;

  ensurePackCap(
    16 + nTiles * 7 + nObs * 3 + nPlayers * 4 + nAllies * 64 + nSpawns * 64,
    16 + nAllies * 40 + nSpawns * 64,
  );

  let ii = 0, fi = 0;
  packI32[ii++] = (spec.seed ?? 1) | 0;
  packI32[ii++] = spec.kindCode ?? 0;
  packI32[ii++] = spec.rect?.r0 ?? 9;
  packI32[ii++] = spec.rect?.r1 ?? 12;
  packI32[ii++] = spec.rect?.c0 ?? 0;
  packI32[ii++] = spec.rect?.c1 ?? 10;
  let cflags = 0;
  if (spec.autoFinish ?? true) cflags |= 1;
  if (spec.rowBottomUp) cflags |= 2;
  if (spec.hasSharedBoss) cflags |= 4;
  if (rows) cflags |= 8;
  packI32[ii++] = cflags;
  packI32[ii++] = nTiles;
  packI32[ii++] = nObs;
  packI32[ii++] = nPlayers;
  packI32[ii++] = nAllies;
  packI32[ii++] = nSpawns;

  packF64[fi++] = spec.timeLimit ?? 180;
  packF64[fi++] = spec.dpInit ?? 10;
  packF64[fi++] = spec.dpPerSec ?? 1;
  packF64[fi++] = spec.dpMax ?? 99;
  packF64[fi++] = spec.startOpCooldown ?? 3;
  packF64[fi++] = spec.sharedBossHp ?? 0;
  packF64[fi++] = spec.sharedBossMaxHp ?? 0;

  for (let i = 0; i < nTiles; i++) {
    const t = tiles[i];
    packI32[ii++] = t.r;
    packI32[ii++] = t.c;
    packI32[ii++] = HEIGHT_CODE[t.height] ?? 0;
    packI32[ii++] = BUILD_CODE[t.build] ?? 0;
    packI32[ii++] = PASS_CODE[t.pass] ?? 2;
    packI32[ii++] = TERRAIN_CODE[t.terrain] ?? 0;
    packI32[ii++] = SPECIAL_CODE[t.special] ?? 0;
  }

  for (let i = 0; i < nObs; i++) {
    const ob = obstacles[i];
    packI32[ii++] = ob.r;
    packI32[ii++] = ob.c;
    packI32[ii++] = ob.kind === 'crate' ? 1 : 0;
  }

  for (let i = 0; i < nPlayers; i++) {
    const p = players[i];
    packI32[ii++] = p.id ?? 0;
    packI32[ii++] = p.colOffset ?? 0;
    packI32[ii++] = p.mirror ? 1 : 0;
    packI32[ii++] = p.coordsField ? 1 : 0;
  }

  packIi = ii;
  packFi = fi;

  for (let i = 0; i < nAllies; i++) {
    const a = allies[i];
    const range = Array.isArray(a.range) ? a.range : null;
    const rn = range ? range.length : 0;
    ensurePackCap(packIi + 32 + rn * 2, packFi + 40);
    let ai = packIi;
    packI32[ai++] = a.playerIdx ?? 0;
    packI32[ai++] = a.kind ?? 0;
    packI32[ai++] = a.r ?? 9;
    packI32[ai++] = a.c ?? 2;
    packI32[ai++] = typeof a.dir === 'string' ? (DIR_CODE[a.dir] ?? 1) : (a.dir ?? 1);
    packI32[ai++] = (a.ground ?? true) ? 1 : 0;
    packI32[ai++] = rn;
    for (let k = 0; k < rn; k++) {
      packI32[ai++] = range[k][0] | 0;
      packI32[ai++] = range[k][1] | 0;
    }
    packIi = ai;
    packBase(a.base ?? a);
    packProfile(a.profile ?? a);
    const sk = a.skill;
    if (sk && typeof sk === 'object') {
      packI32[packIi++] = 1;
      let sf = ((sk.spType ?? 0) & 0xFF) << 8;
      if (sk.enabled ?? true) sf |= 1;
      if (sk.autoCast ?? true) sf |= 2;
      if (sk.canHitFlyOverride !== undefined) {
        sf |= 4;
        if (sk.canHitFlyOverride) sf |= 8;
      }
      packI32[packIi++] = sf;
      packI32[packIi++] = sk.dmgTypeOverride ?? -1;
      packI32[packIi++] = sk.maxTargetsOverride ?? 0;
      packI32[packIi++] = sk.rangeExtendBonus ?? 0;
      packF64[packFi++] = sk.spCost ?? 20;
      packF64[packFi++] = sk.initSp ?? 0;
      packF64[packFi++] = sk.duration ?? 10;
      packF64[packFi++] = sk.atkPctBonus ?? 0;
      packF64[packFi++] = sk.defPctBonus ?? 0;
      packF64[packFi++] = sk.aspdBonus ?? 0;
      packF64[packFi++] = sk.dmgMulOverride ?? 0;
    } else {
      packI32[packIi++] = 0;
    }
  }

  for (let i = 0; i < nSpawns; i++) {
    const s = spawns[i];
    const legs = Array.isArray(s.legs) ? s.legs : null;
    const ln = legs ? legs.length : 0;
    ensurePackCap(packIi + 24 + ln * 3, packFi + 36 + ln * 3);
    let si = packIi, sf = packFi;
    packI32[si++] = s.playerIdx ?? 0;
    packI32[si++] = s.defId ?? 0;
    packI32[si++] = (s.motion === 'FLY' || s.motion === 1) ? 1 : 0;
    let sflags = 0;
    if (s.isBoss) sflags |= 1;
    if (s.precounted ?? true) sflags |= 2;
    if (s.allowDiagonal ?? true) sflags |= 4;
    packI32[si++] = sflags;
    packI32[si++] = s.blockWeight ?? 1;
    packI32[si++] = s.lpr ?? 1;
    packI32[si++] = ln;
    packF64[sf++] = s.time ?? 0;
    packF64[sf++] = s.x ?? 10;
    packF64[sf++] = s.y ?? 9;
    for (let l = 0; l < ln; l++) {
      const lg = legs[l];
      packI32[si++] = lg.type ?? 0;
      packI32[si++] = lg.r ?? 9;
      packI32[si++] = lg.c ?? 2;
      packF64[sf++] = lg.waitTime ?? 0;
      packF64[sf++] = lg.ox ?? 0;
      packF64[sf++] = lg.oy ?? 0;
    }
    packIi = si;
    packFi = sf;
    packBase(s.base ?? s);
    packProfile(s.profile ?? s);
  }

  return native.battleCreatePacked(packI32, packIi, packF64, packFi, rows ? encodeRows(rows) : null);
}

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
    if (native.battleCreatePacked) {
      this._h = createPackedHandle(native, spec);
      return;
    }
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
  attachSharedGrid(grid) { this._n.battleAttachSharedGrid(this._h, grid._h ?? grid); }
  reserve(units = 0, allies = 0, routes = 0, spawns = 0) {
    return this._n.battleReserve(this._h, units, allies, routes, spawns);
  }
  reset(newSeed) { this._n.battleReset(this._h, newSeed >>> 0); }
  emitSnap(fieldId = 'f0') { return this._n.battleEmitSnap(this._h, fieldId); }
  emitSync(battleId = 'b0') { return this._n.battleEmitSync(this._h, battleId); }
  emitDamage(fieldId = 'f0', kind = 'normal', round = 1) {
    return this._n.battleEmitDamage(this._h, fieldId, kind, round);
  }

  runToEnd(maxSeconds = 3600) {
    const r = this._n.battleRunToEnd(this._h, maxSeconds);
    return { ...r, reasonName: REASON_NAME[r.reason] ?? 'none' };
  }

  result() {
    const r = this._n.battleResult(this._h);
    return { ...r, reasonName: REASON_NAME[r.reason] ?? 'none' };
  }
}

/** Persistent multi-threaded NUMA-aware C battle pool for 3,000+ concurrent matches & batch rollouts. */
export class NativePool {
  constructor(native, numThreads = 4) {
    this._n = native;
    this.numThreads = numThreads;
    this._h = native.poolCreate(numThreads);
  }

  numaNodes() { return this._n.poolNumaNodes(this._h); }

  stepBatch(battles, ticks = 1) {
    const handles = battles.map(b => b._h ?? b);
    this._n.poolStepBatch(this._h, handles, ticks);
  }

  runBatch(battles, maxSeconds = 3600) {
    const handles = battles.map(b => b._h ?? b);
    return this._n.poolRunBatch(this._h, handles, maxSeconds).map(r => ({
      ...r,
      reasonName: REASON_NAME[r.reason] ?? 'none',
    }));
  }
}

/** Zero-GC C arena stateTransport / stateDelta batch engine. */
export class NativeStateDelta {
  constructor(native, initialCap = 256) {
    this._n = native;
    this._h = native.stateDeltaCreate(initialCap);
  }
  enable(socketId, enabled = true) { this._n.stateDeltaEnable(this._h, socketId >>> 0, !!enabled); }
  resetSocket(socketId) { this._n.stateDeltaResetSocket(this._h, socketId >>> 0); }
  intern(kind, bufOrStr) {
    const buf = typeof bufOrStr === 'string' ? Buffer.from(bufOrStr, 'utf8') : bufOrStr;
    return this._n.stateDeltaIntern(this._h, kind === 'm.private' || kind === 1 ? 1 : 0, buf);
  }
  release(snapId) { this._n.stateDeltaRelease(this._h, BigInt(snapId)); }
  prepareBatch(kind, snapId, socketIds) {
    const u32 = socketIds instanceof Uint32Array ? socketIds : Uint32Array.from(socketIds);
    return this._n.stateDeltaPrepareBatch(this._h, kind === 'm.private' || kind === 1 ? 1 : 0, BigInt(snapId), u32);
  }
  commit(socketId, kind, snapId) {
    this._n.stateDeltaCommit(this._h, socketId >>> 0, kind === 'm.private' || kind === 1 ? 1 : 0, BigInt(snapId));
  }
}

/** O(1) Coop Lobby & Listed Public Room Directory C engine. */
export class NativeLobby {
  constructor(native, initialSessions = 256, initialRooms = 64) {
    this._n = native;
    this._h = native.lobbyCreate(initialSessions, initialRooms);
  }
  registerSession(playerId, name, addrHash = 0, nowMs = Date.now()) {
    return this._n.lobbyRegisterSession(this._h, playerId, name, addrHash >>> 0, nowMs);
  }
  createRoom(hostIdx, { mode = 1, difficulty = 0, capacity = 4, listed = false } = {}, nowMs = Date.now()) {
    return this._n.lobbyCreateRoom(this._h, hostIdx, mode, difficulty, capacity, !!listed, nowMs);
  }
  listRoomsJson() { return this._n.lobbyListRoomsJson(this._h); }
  emitPresenceJson(seq = 1, nowMs = Date.now()) { return this._n.lobbyEmitPresenceJson(this._h, seq, nowMs); }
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

  prewarm() {
    this._n.gridPrewarm(this._h);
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
      createPool: (numThreads = 4) => new NativePool(native, numThreads),
      createStateDelta: (cap = 256) => new NativeStateDelta(native, cap),
      createLobby: (sessions = 256, rooms = 64) => new NativeLobby(native, sessions, rooms),
      net: {
        wsMaskInplace: native.wsMaskInplace,
        utf8Valid: native.utf8Valid,
        inspectFrame: native.netInspectFrame,
        jsonHashIgnoreServerNow: native.jsonHashIgnoreServerNow,
      },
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
