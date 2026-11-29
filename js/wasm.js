// js/wasm.js — Browser & Node.js WebAssembly Local-Replica Backend Adapter
// Runs the exact deterministic C23 ShBattle + detmath + grid + syncHash + sh_wire
// directly in WASM linear memory with plug-and-play parity to js/backend.js.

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
const TEXT_ENC = new TextEncoder();
const TEXT_DEC = new TextDecoder('utf-8');

/** Internal linear-memory arena & scratch manager (safe across WASM memory.grow). */
class WasmRuntime {
  constructor(exports) {
    this.ex = exports;
    this.mem = exports.memory;
    this._buf = null;
    this._u8 = null;
    this._i32 = null;
    this._f64 = null;

    /* Reusable scratch buffers inside WASM linear memory (zero per-call allocs) */
    this.i32Cap = 1024;
    this.i32Ptr = exports.sh_wasm_alloc(this.i32Cap * 4);
    this.f64Cap = 1024;
    this.f64Ptr = exports.sh_wasm_alloc(this.f64Cap * 8);
    this.strCap = 1024;
    this.strPtr = exports.sh_wasm_alloc(this.strCap);
    this.jsonCap = 65536;
    this.jsonPtr = exports.sh_wasm_alloc(this.jsonCap);
    this.resF64Ptr = exports.sh_wasm_alloc(4 * 8);
    this.resI32Ptr = exports.sh_wasm_alloc(8 * 4);
    this.rowsPtr = exports.sh_wasm_alloc(19 * 21);
    this.pathPtr = exports.sh_wasm_alloc(19 * 21 * 4 * 4);
  }

  _syncViews() {
    if (this._buf !== this.mem.buffer) {
      this._buf = this.mem.buffer;
      this._u8 = new Uint8Array(this._buf);
      this._i32 = new Int32Array(this._buf);
      this._f64 = new Float64Array(this._buf);
    }
  }

  u8() { this._syncViews(); return this._u8; }
  i32() { this._syncViews(); return this._i32; }
  f64() { this._syncViews(); return this._f64; }

  ensureI32(count) {
    if (count <= this.i32Cap) return this.i32Ptr;
    let next = this.i32Cap;
    while (next < count) next *= 2;
    this.ex.sh_wasm_free(this.i32Ptr);
    this.i32Ptr = this.ex.sh_wasm_alloc(next * 4);
    this.i32Cap = next;
    return this.i32Ptr;
  }

  ensureF64(count) {
    if (count <= this.f64Cap) return this.f64Ptr;
    let next = this.f64Cap;
    while (next < count) next *= 2;
    this.ex.sh_wasm_free(this.f64Ptr);
    this.f64Ptr = this.ex.sh_wasm_alloc(next * 8);
    this.f64Cap = next;
    return this.f64Ptr;
  }

  ensureJson(bytes) {
    if (bytes <= this.jsonCap) return this.jsonPtr;
    let next = this.jsonCap;
    while (next < bytes) next *= 2;
    this.ex.sh_wasm_free(this.jsonPtr);
    this.jsonPtr = this.ex.sh_wasm_alloc(next);
    this.jsonCap = next;
    return this.jsonPtr;
  }

  writeCString(str, offset = 0) {
    const encoded = TEXT_ENC.encode(str ?? '');
    const need = offset + encoded.length + 1;
    if (need > this.strCap) {
      let next = this.strCap;
      while (next < need) next *= 2;
      this.ex.sh_wasm_free(this.strPtr);
      this.strPtr = this.ex.sh_wasm_alloc(next);
      this.strCap = next;
    }
    const u8 = this.u8();
    const ptr = this.strPtr + offset;
    u8.set(encoded, ptr);
    u8[ptr + encoded.length] = 0;
    return { ptr, len: encoded.length, nextOffset: offset + encoded.length + 1 };
  }

  readUtf8(ptr, len) {
    if (len <= 0) return '';
    return TEXT_DEC.decode(this.u8().subarray(ptr, ptr + len));
  }

  encodeRows(rows) {
    const u8 = this.u8();
    const base = this.rowsPtr;
    u8.fill(88, base, base + 19 * 21); // 'X'
    const rlen = rows.length < 19 ? rows.length : 19;
    for (let r = 0; r < rlen; r++) {
      const s = rows[r];
      if (!s) continue;
      const clen = s.length < 21 ? s.length : 21;
      const off = base + r * 21;
      for (let c = 0; c < clen; c++) u8[off + c] = s.charCodeAt(c);
    }
    return { ptr: base, count: rlen };
  }

  decodeResult() {
    const f = this.f64();
    const iv = this.i32();
    const fi = this.resF64Ptr >> 3;
    const ii = this.resI32Ptr >> 2;
    const reason = iv[ii + 1];
    return {
      time: f[fi + 0],
      totalAllyDmg: f[fi + 1],
      totalAllyHeal: f[fi + 2],
      sharedBossHp: f[fi + 3],
      tickCount: iv[ii + 0],
      reason,
      reasonName: REASON_NAME[reason] ?? 'none',
      killed: iv[ii + 2],
      total: iv[ii + 3],
      leakedCount: iv[ii + 4],
      unspawnedCount: iv[ii + 5],
      stateHash: iv[ii + 6] >>> 0,
      rngState: iv[ii + 7] >>> 0,
    };
  }

  dispose() {
    const ex = this.ex;
    ex.sh_wasm_free(this.i32Ptr);
    ex.sh_wasm_free(this.f64Ptr);
    ex.sh_wasm_free(this.strPtr);
    ex.sh_wasm_free(this.jsonPtr);
    ex.sh_wasm_free(this.resF64Ptr);
    ex.sh_wasm_free(this.resI32Ptr);
    ex.sh_wasm_free(this.rowsPtr);
    ex.sh_wasm_free(this.pathPtr);
  }
}

function packBaseInto(i32, ii, f64, fi, b) {
  i32[ii++] = b.immunities ?? 0;
  i32[ii++] = b.meleeApply ? 1 : 0;
  i32[ii++] = b.rank ?? 0;
  f64[fi++] = b.maxHp ?? 1000;
  f64[fi++] = b.atk ?? 100;
  f64[fi++] = b.def ?? 0;
  f64[fi++] = b.res ?? 0;
  f64[fi++] = b.aspd ?? 100;
  f64[fi++] = b.bat ?? 1;
  f64[fi++] = b.blockCnt ?? 0;
  f64[fi++] = b.moveSpeed ?? 0;
  f64[fi++] = b.spRecovery ?? 1;
  f64[fi++] = b.tauntLevel ?? 0;
  f64[fi++] = b.massLevel ?? 0;
  f64[fi++] = b.hpRecoveryPerSec ?? 0;
  f64[fi++] = b.cost ?? 10;
  f64[fi++] = b.respawnTime ?? 15;
  f64[fi++] = b.rangeRadius ?? 0;
  f64[fi++] = b.epDamageResistance ?? 0;
  f64[fi++] = b.attackWindup ?? 0;
  f64[fi++] = b.attackClip ?? 0;
  return { ii, fi };
}

function packProfileInto(i32, ii, f64, fi, p) {
  const dt = p.dmgType;
  const pr = p.priority;
  i32[ii++] = typeof dt === 'string' ? (DMG_TYPE_CODE[dt] ?? 0) : (dt ?? 0);
  i32[ii++] = typeof pr === 'string' ? (PRIO_CODE[pr] ?? 0) : (pr ?? 0);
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
  i32[ii++] = bm;
  i32[ii++] = p.maxTargets ?? 1;
  i32[ii++] = p.multiHit ?? 1;
  i32[ii++] = p.elemId ?? -1;
  f64[fi++] = p.dmgMul ?? 1;
  f64[fi++] = p.splashRadius ?? 0;
  f64[fi++] = p.splashMul ?? 1;
  f64[fi++] = p.projectileSpeed ?? 0;
  f64[fi++] = p.defIgnoreFlat ?? 0;
  f64[fi++] = p.defIgnorePct ?? 0;
  f64[fi++] = p.resIgnoreFlat ?? 0;
  f64[fi++] = p.resIgnorePct ?? 0;
  f64[fi++] = p.elemRatio ?? 0;
  return { ii, fi };
}

/** JS-compatible wrapper around a WASM linear-memory ShGrid handle. */
export class WasmGrid {
  constructor(rt, stage, rect) {
    this._rt = rt;
    this.rect = rect;
    this._h = rt.ex.sh_wasm_grid_create(rect.r0, rect.r1, rect.c0, rect.c1);
    if (stage && Array.isArray(stage.rows)) {
      const { ptr, count } = rt.encodeRows(stage.rows);
      rt.ex.sh_wasm_grid_load_rows(this._h, ptr, count);
    }
    if (stage && Array.isArray(stage.tiles)) {
      for (let r = 0; r < 19; r++) {
        for (let c = 0; c < 21; c++) {
          const t = stage.tiles[r * 21 + c];
          if (!t) continue;
          rt.ex.sh_wasm_grid_set_tile(
            this._h, r, c,
            HEIGHT_CODE[t.height] ?? 0,
            BUILD_CODE[t.build] ?? 0,
            PASS_CODE[t.pass] ?? 2,
            TERRAIN_CODE[t.terrain ?? 'none'] ?? 0,
            SPECIAL_CODE[t.special ?? 'none'] ?? 0,
          );
        }
      }
      rt.ex.sh_wasm_grid_finalize(this._h);
    }
  }

  setObstacle(r, c, on, kind = 'block') {
    this._rt.ex.sh_wasm_grid_set_obstacle(this._h, r, c, on ? 1 : 0, kind === 'crate' ? 1 : 0);
  }

  prewarm() {
    this._rt.ex.sh_wasm_grid_prewarm(this._h);
  }

  waypoints(sr, sc, er, ec, { allowDiagonal = true, ignoreObstacles = false } = {}) {
    const n = this._rt.ex.sh_wasm_grid_waypoints(
      this._h, sr, sc, er, ec, allowDiagonal ? 1 : 0, ignoreObstacles ? 1 : 0,
      this._rt.pathPtr, 19 * 21,
    );
    if (n < 0) return null;
    const i32 = this._rt.i32();
    const base = this._rt.pathPtr >> 2;
    const out = new Array(n);
    for (let i = 0; i < n; i++) {
      out[i] = [i32[base + i * 2], i32[base + i * 2 + 1]];
    }
    return out;
  }

  findPath(sr, sc, er, ec, { ignoreObstacles = false } = {}) {
    const n = this._rt.ex.sh_wasm_grid_find_path(
      this._h, sr, sc, er, ec, ignoreObstacles ? 1 : 0,
      this._rt.pathPtr, 19 * 21 * 2,
    );
    if (n < 0) return null;
    const i32 = this._rt.i32();
    const base = this._rt.pathPtr >> 2;
    const out = new Array(n);
    for (let i = 0; i < n; i++) {
      out[i] = [i32[base + i * 2], i32[base + i * 2 + 1]];
    }
    return out;
  }

  fieldLength(er, ec, k, { allowDiagonal = true, ignoreObstacles = false } = {}) {
    return this._rt.ex.sh_wasm_grid_field_length(
      this._h, er, ec, k, allowDiagonal ? 1 : 0, ignoreObstacles ? 1 : 0,
    );
  }

  straightClear(x, y, p) {
    return this._rt.ex.sh_wasm_grid_straight_clear(this._h, x, y, p.y, p.x) !== 0;
  }

  destroy() {
    if (this._h) {
      this._rt.ex.sh_wasm_grid_destroy(this._h);
      this._h = 0;
    }
  }
}

/** JS-compatible wrapper around a WASM linear-memory ShBattle local replica. */
export class WasmBattle {
  constructor(rt, spec = {}) {
    this._rt = rt;
    let flags = 0;
    if (spec.autoFinish ?? true) flags |= 1;
    if (spec.rowBottomUp) flags |= 2;
    if (spec.hasSharedBoss) flags |= 4;

    this._h = rt.ex.sh_wasm_battle_create(
      (spec.seed ?? 1) >>> 0,
      spec.kindCode ?? 0,
      spec.rect?.r0 ?? 9,
      spec.rect?.r1 ?? 12,
      spec.rect?.c0 ?? 0,
      spec.rect?.c1 ?? 10,
      spec.timeLimit ?? 180,
      spec.dpInit ?? 10,
      spec.dpPerSec ?? 1,
      spec.dpMax ?? 99,
      spec.startOpCooldown ?? 3,
      flags,
      spec.sharedBossHp ?? 0,
      spec.sharedBossMaxHp ?? 0,
    );

    if (Array.isArray(spec.rows)) {
      const { ptr, count } = rt.encodeRows(spec.rows);
      rt.ex.sh_wasm_battle_load_rows(this._h, ptr, count);
    }
    if (Array.isArray(spec.tiles)) {
      for (const t of spec.tiles) {
        rt.ex.sh_wasm_battle_set_tile(
          this._h, t.r, t.c,
          HEIGHT_CODE[t.height] ?? 0,
          BUILD_CODE[t.build] ?? 0,
          PASS_CODE[t.pass] ?? 2,
          TERRAIN_CODE[t.terrain ?? 'none'] ?? 0,
          SPECIAL_CODE[t.special ?? 'none'] ?? 0,
        );
      }
      rt.ex.sh_wasm_battle_finalize_tiles(this._h);
    }
    if (Array.isArray(spec.obstacles)) {
      for (const ob of spec.obstacles) {
        rt.ex.sh_wasm_battle_set_obstacle(this._h, ob.r, ob.c, 1, ob.kind === 'crate' ? 1 : 0);
      }
    }
    if (Array.isArray(spec.players)) {
      for (const p of spec.players) {
        rt.ex.sh_wasm_battle_add_player(
          this._h, p.id ?? 0, p.colOffset ?? 0, p.mirror ? 1 : 0, p.coordsField ? 1 : 0,
        );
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
    const rt = this._rt;
    const range = Array.isArray(a.range) ? a.range : null;
    const rn = range ? range.length : 0;
    const iPtr = rt.ensureI32(32 + rn * 2);
    const fPtr = rt.ensureF64(40);
    const i32 = rt.i32();
    const f64 = rt.f64();
    let ii = iPtr >> 2;
    let fi = fPtr >> 3;

    i32[ii++] = a.playerIdx ?? 0;
    i32[ii++] = a.kind ?? 0;
    i32[ii++] = a.r ?? 9;
    i32[ii++] = a.c ?? 2;
    i32[ii++] = typeof a.dir === 'string' ? (DIR_CODE[a.dir] ?? 1) : (a.dir ?? 1);
    i32[ii++] = (a.ground ?? true) ? 1 : 0;
    i32[ii++] = a.defId ?? 0;
    i32[ii++] = rn;
    for (let k = 0; k < rn; k++) {
      i32[ii++] = range[k][0] | 0;
      i32[ii++] = range[k][1] | 0;
    }

    ({ ii, fi } = packBaseInto(i32, ii, f64, fi, a.base ?? a));
    ({ ii, fi } = packProfileInto(i32, ii, f64, fi, a.profile ?? a));

    const sk = a.skill;
    if (sk && typeof sk === 'object') {
      i32[ii++] = 1;
      let sf = ((sk.spType ?? 0) & 0xFF) << 8;
      if (sk.enabled ?? true) sf |= 1;
      if (sk.autoCast ?? true) sf |= 2;
      if (sk.canHitFlyOverride !== undefined) {
        sf |= 4;
        if (sk.canHitFlyOverride) sf |= 8;
      }
      i32[ii++] = sf;
      i32[ii++] = sk.dmgTypeOverride ?? -1;
      i32[ii++] = sk.maxTargetsOverride ?? 0;
      i32[ii++] = sk.rangeExtendBonus ?? 0;
      f64[fi++] = sk.spCost ?? 20;
      f64[fi++] = sk.initSp ?? 0;
      f64[fi++] = sk.duration ?? 10;
      f64[fi++] = sk.atkPctBonus ?? 0;
      f64[fi++] = sk.defPctBonus ?? 0;
      f64[fi++] = sk.aspdBonus ?? 0;
      f64[fi++] = sk.dmgMulOverride ?? 0;
    } else {
      i32[ii++] = 0;
    }

    return rt.ex.sh_wasm_battle_add_ally(this._h, iPtr, fPtr);
  }

  addSpawn(s) {
    const rt = this._rt;
    const legs = Array.isArray(s.legs) ? s.legs : null;
    const ln = legs ? legs.length : 0;
    const iPtr = rt.ensureI32(24 + ln * 3);
    const fPtr = rt.ensureF64(36 + ln * 3);
    const i32 = rt.i32();
    const f64 = rt.f64();
    let ii = iPtr >> 2;
    let fi = fPtr >> 3;

    i32[ii++] = s.playerIdx ?? 0;
    i32[ii++] = s.defId ?? 0;
    i32[ii++] = (s.motion === 'FLY' || s.motion === 1) ? 1 : 0;
    let sflags = 0;
    if (s.isBoss) sflags |= 1;
    if (s.precounted ?? true) sflags |= 2;
    if (s.allowDiagonal ?? true) sflags |= 4;
    i32[ii++] = sflags;
    i32[ii++] = s.blockWeight ?? 1;
    i32[ii++] = s.lpr ?? 1;
    i32[ii++] = ln;

    f64[fi++] = s.time ?? 0;
    f64[fi++] = s.x ?? 10;
    f64[fi++] = s.y ?? 9;

    for (let l = 0; l < ln; l++) {
      const lg = legs[l];
      i32[ii++] = lg.type ?? 0;
      i32[ii++] = lg.r ?? 9;
      i32[ii++] = lg.c ?? 2;
      f64[fi++] = lg.waitTime ?? 0;
      f64[fi++] = lg.ox ?? 0;
      f64[fi++] = lg.oy ?? 0;
    }

    ({ ii, fi } = packBaseInto(i32, ii, f64, fi, s.base ?? s));
    ({ ii, fi } = packProfileInto(i32, ii, f64, fi, s.profile ?? s));

    return rt.ex.sh_wasm_battle_add_spawn(this._h, iPtr, fPtr);
  }

  attachSharedGrid(grid) {
    this._rt.ex.sh_wasm_battle_attach_shared_grid(this._h, grid._h ?? grid);
  }

  start() { this._rt.ex.sh_wasm_battle_start(this._h); }
  step() { return this._rt.ex.sh_wasm_battle_step(this._h) !== 0; }
  advance(ticks) { return this._rt.ex.sh_wasm_battle_advance(this._h, ticks); }
  reset(newSeed) { this._rt.ex.sh_wasm_battle_reset(this._h, newSeed >>> 0); }
  stateHash() { return this._rt.ex.sh_wasm_battle_state_hash(this._h) >>> 0; }
  isSyncTick() { return this._rt.ex.sh_wasm_battle_is_sync_tick(this._h) !== 0; }

  /** Emit wire-exact b.snap JSON directly from WASM linear memory (zero V8 objects). */
  emitSnap(fieldId = '') {
    const rt = this._rt;
    const { ptr: fPtr } = rt.writeCString(fieldId);
    let len = rt.ex.sh_wasm_battle_emit_snap(this._h, fPtr, rt.jsonPtr, rt.jsonCap) >>> 0;
    if (len >= rt.jsonCap) {
      rt.ensureJson(len + 1);
      const { ptr: fPtr2 } = rt.writeCString(fieldId);
      len = rt.ex.sh_wasm_battle_emit_snap(this._h, fPtr2, rt.jsonPtr, rt.jsonCap) >>> 0;
    }
    return rt.readUtf8(rt.jsonPtr, len);
  }

  /** Emit wire-exact b.sync JSON directly from WASM linear memory. */
  emitSync(battleId = '') {
    const rt = this._rt;
    const { ptr: bPtr } = rt.writeCString(battleId);
    let len = rt.ex.sh_wasm_battle_emit_sync(this._h, bPtr, rt.jsonPtr, rt.jsonCap) >>> 0;
    if (len >= rt.jsonCap) {
      rt.ensureJson(len + 1);
      const { ptr: bPtr2 } = rt.writeCString(battleId);
      len = rt.ex.sh_wasm_battle_emit_sync(this._h, bPtr2, rt.jsonPtr, rt.jsonCap) >>> 0;
    }
    return rt.readUtf8(rt.jsonPtr, len);
  }

  /** Emit wire-exact b.damage JSON directly from WASM linear memory. */
  emitDamage(fieldId = '', kind = 'normal', round = 1) {
    const rt = this._rt;
    const s1 = rt.writeCString(fieldId, 0);
    const s2 = rt.writeCString(kind, s1.nextOffset);
    let len = rt.ex.sh_wasm_battle_emit_damage(
      this._h, s1.ptr, s2.ptr, round | 0, 0, rt.jsonPtr, rt.jsonCap,
    ) >>> 0;
    if (len >= rt.jsonCap) {
      rt.ensureJson(len + 1);
      const r1 = rt.writeCString(fieldId, 0);
      const r2 = rt.writeCString(kind, r1.nextOffset);
      len = rt.ex.sh_wasm_battle_emit_damage(
        this._h, r1.ptr, r2.ptr, round | 0, 0, rt.jsonPtr, rt.jsonCap,
      ) >>> 0;
    }
    return rt.readUtf8(rt.jsonPtr, len);
  }

  runToEnd(maxSeconds = 3600) {
    this._rt.ex.sh_wasm_battle_run_to_end(
      this._h, maxSeconds, this._rt.resF64Ptr, this._rt.resI32Ptr,
    );
    return this._rt.decodeResult();
  }

  result() {
    this._rt.ex.sh_wasm_battle_result(this._h, this._rt.resF64Ptr, this._rt.resI32Ptr);
    return this._rt.decodeResult();
  }

  destroy() {
    if (this._h) {
      this._rt.ex.sh_wasm_battle_destroy(this._h);
      this._h = 0;
    }
  }
}

async function instantiateWasmSource(source, imports) {
  if (source instanceof WebAssembly.Instance) return source;
  if (source instanceof WebAssembly.Module) {
    return WebAssembly.instantiate(source, imports);
  }
  if (source instanceof ArrayBuffer || ArrayBuffer.isView(source)) {
    const bytes = source instanceof ArrayBuffer
      ? source
      : new Uint8Array(source.buffer, source.byteOffset, source.byteLength);
    const res = await WebAssembly.instantiate(bytes, imports);
    return res.instance;
  }
  if (typeof Response !== 'undefined' && source instanceof Response) {
    if (typeof WebAssembly.instantiateStreaming === 'function') {
      try {
        const res = await WebAssembly.instantiateStreaming(source.clone(), imports);
        return res.instance;
      } catch {
        // Fallback when MIME type is not application/wasm
      }
    }
    const buf = await source.arrayBuffer();
    const res = await WebAssembly.instantiate(buf, imports);
    return res.instance;
  }
  if (typeof source === 'string' || (typeof URL !== 'undefined' && source instanceof URL)) {
    const urlStr = String(source);
    const isHttp = urlStr.startsWith('http://') || urlStr.startsWith('https://') || urlStr.startsWith('/');
    if (typeof fetch === 'function' && (typeof window !== 'undefined' || isHttp)) {
      const resp = await fetch(source);
      if (!resp.ok) throw new Error(`Failed to fetch WASM module (${resp.status}): ${urlStr}`);
      return instantiateWasmSource(resp, imports);
    }
    /* Node.js local file fallback */
    const fs = await import('node:fs/promises');
    const buf = await fs.readFile(source);
    const res = await WebAssembly.instantiate(buf, imports);
    return res.instance;
  }
  throw new TypeError('createWasmBackend expects ArrayBuffer, Uint8Array, WebAssembly.Module/Instance, Response, URL, or path string');
}

/**
 * Create a plug-and-play Stronghold WebAssembly compute backend for browsers & Node.js.
 * Exposes the exact same interface as createBackend() in js/backend.js, plus zero-copy
 * b.snap / b.sync / b.damage wire emitters backed by WASM linear memory.
 *
 * @param {ArrayBuffer|ArrayBufferView|WebAssembly.Module|WebAssembly.Instance|Response|URL|string} wasmBytesOrUrl
 * @param {{ imports?: WebAssembly.Imports, fallback?: (() => any)|object, strict?: boolean }} [opts]
 */
export async function createWasmBackend(wasmBytesOrUrl, opts = {}) {
  let instance;
  try {
    if (typeof WebAssembly === 'undefined') {
      throw new Error('WebAssembly is not supported in this runtime');
    }
    const imports = opts.imports ?? {};
    instance = await instantiateWasmSource(wasmBytesOrUrl, imports);
  } catch (err) {
    if (!opts.strict && opts.fallback) {
      return typeof opts.fallback === 'function' ? opts.fallback(err) : opts.fallback;
    }
    throw err;
  }

  const ex = instance.exports;
  const rt = new WasmRuntime(ex);

  return {
    mode: 'wasm',
    abiVersion: ex.sh_wasm_abi_version ? (ex.sh_wasm_abi_version() >>> 0) : 1,
    wasm: ex,
    memory: ex.memory,
    detmath: {
      hypot: ex.sh_wasm_detmath_hypot,
      roundHalfEven: ex.sh_wasm_detmath_round_half_even,
      powi: ex.sh_wasm_detmath_powi,
      sin: ex.sh_wasm_detmath_sin,
      cos: ex.sh_wasm_detmath_cos,
      atan2: ex.sh_wasm_detmath_atan2,
    },
    rng: {
      deriveSeed(seed, salt = '') {
        const { ptr, len } = rt.writeCString(String(salt));
        return ex.sh_wasm_rng_derive_seed(seed >>> 0, ptr, len) >>> 0;
      },
      stepBatch(state, count = 1) {
        const n = Math.max(0, count | 0);
        const ptr = rt.ensureF64(n);
        const nextState = ex.sh_wasm_rng_step_batch(state >>> 0, ptr, n) >>> 0;
        const values = new Float64Array(n);
        if (n > 0) {
          values.set(rt.f64().subarray(ptr >> 3, (ptr >> 3) + n));
        }
        return { values, state: nextState };
      },
    },
    mitigate(amount, type, target = {}, ign = {}) {
      const code = typeof type === 'string' ? (DMG_TYPE_CODE[type] ?? 0) : (type ?? 0);
      return ex.sh_wasm_mitigate(
        amount,
        code,
        target.def ?? 0,
        target.res ?? 0,
        ign.defIgnoreFlat ?? 0,
        ign.defIgnorePct ?? 0,
        ign.resIgnoreFlat ?? 0,
        ign.resIgnorePct ?? 0,
        ign.elementalRes ?? 0,
      );
    },
    createGrid(stage, rect) { return new WasmGrid(rt, stage, rect); },
    createBattle(spec) { return new WasmBattle(rt, spec); },
    dispose() { rt.dispose(); },
  };
}
