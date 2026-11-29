// js/adapters/stateTransport.js — Production drop-in replacement for Stronghold-Protocol's server/stateTransport.js
// Backed by zero-GC C23 ShStateDelta (NativeStateDelta) with automatic safe JS fallback when native addon is absent.

import { loadNative } from '../native.js';
import { NativeStateDelta } from '../backend.js';

export const STATE_DELTA_VERSION = 1;
const isStateKind = (kind) => kind === 'm.public' || kind === 'm.private';
const TERMINAL_PHASES = new Set(['RESULT', 'ENDED']);
const FULL_OVERHEAD = 64;
const MAX_OPS = 4096;
const MAX_DEPTH = 64;
const noop = () => {};

const native = loadNative();
export const usingNative = !!(
  native &&
  typeof native.stateDeltaCreate === 'function' &&
  typeof native.stateDeltaIntern === 'function' &&
  typeof native.stateDeltaPrepareBatch === 'function' &&
  typeof native.stateDeltaCommit === 'function'
);

/** Frames and bytes by encoding, for /metrics (exact Stronghold-Protocol schema). */
export const stateDeltaStats = {
  full: 0,
  delta: 0,
  fullBytes: 0,
  deltaBytes: 0,
  plainBytesAvoided: 0,
};

// ---- Native ShStateDelta state -----------------------------------------------------------------------------------

const SNAP_RING_SIZE = 256;
let nativeEngine = usingNative ? new NativeStateDelta(native, 256) : null;
let nextSocketId = 1;
const freeSocketIds = [];
/** @type {WeakMap<object, number>} ws -> native uint32 socket id */
let wsToId = new WeakMap();
/** @type {WeakMap<object, { encoded: string, bytes: number, kind: string, snapId: bigint, ringIdx: number }>} */
let msgToSnap = new WeakMap();
/** Bounded ring of caller-owned snapIds for deterministic O(1) C arena release without per-frame FinalizationRegistry cost */
let snapRing = new BigUint64Array(SNAP_RING_SIZE);
let snapRingCursor = 0;

const singleSockScratch = new Uint32Array(1);
let batchSockScratch = new Uint32Array(64);

const socketCleanup = usingNative
  ? new FinalizationRegistry((id) => {
    if (nativeEngine) nativeEngine.enable(id, false);
    freeSocketIds.push(id);
  })
  : null;

function allocSocketId(ws) {
  let id = wsToId.get(ws);
  if (id !== undefined) return id;
  id = freeSocketIds.length > 0 ? freeSocketIds.pop() : nextSocketId++;
  wsToId.set(ws, id);
  socketCleanup.register(ws, id, ws);
  return id;
}

function internNativeSnapshot(msg, kind, encoded) {
  const isObj = msg && typeof msg === 'object';
  if (isObj) {
    const cached = msgToSnap.get(msg);
    if (cached && cached.encoded === encoded && cached.kind === kind && snapRing[cached.ringIdx] === cached.snapId) {
      return cached;
    }
  }
  const buf = Buffer.from(encoded, 'utf8');
  const snapId = nativeEngine.intern(kind, buf);
  if (snapId === 0n) return null;

  const idx = snapRingCursor;
  snapRingCursor = (idx + 1) & (SNAP_RING_SIZE - 1);
  const evicted = snapRing[idx];
  if (evicted !== 0n) nativeEngine.release(evicted);
  snapRing[idx] = snapId;

  const entry = { encoded, bytes: buf.length, kind, snapId, ringIdx: idx };
  if (isObj) msgToSnap.set(msg, entry);
  return entry;
}

// ---- Pure-JS fallback state (exact Stronghold-Protocol algorithm) ------------------------------------------------

const record = (v) => v !== null && typeof v === 'object' && !Array.isArray(v);
const safeKey = (k) => typeof k === 'string' && k !== '__proto__' && k !== 'prototype' && k !== 'constructor';

function diffStateJs(before, after) {
  const ops = [], path = [];
  let overflow = false;
  const emit = (value, remove = false) => {
    if (ops.length >= MAX_OPS || path.length > MAX_DEPTH) { overflow = true; return; }
    ops.push(remove ? [path.slice()] : [path.slice(), value]);
  };
  const child = (key, a, b) => {
    path.push(key);
    walk(a, b);
    path.pop();
  };
  const walk = (a, b) => {
    if (overflow || a === b) return;
    if (path.length > MAX_DEPTH) { overflow = true; return; }
    if (Array.isArray(a) && Array.isArray(b) && a.length === b.length) {
      for (let i = 0; i < b.length && !overflow; i++) child(i, a[i], b[i]);
    } else if (record(a) && record(b)) {
      for (const key of Object.keys(a)) {
        if (Object.hasOwn(b, key)) continue;
        if (!safeKey(key)) { overflow = true; return; }
        path.push(key); emit(undefined, true); path.pop();
        if (overflow) return;
      }
      for (const key of Object.keys(b)) {
        if (!safeKey(key)) { overflow = true; return; }
        if (Object.hasOwn(a, key)) child(key, a[key], b[key]);
        else { path.push(key); emit(b[key]); path.pop(); }
        if (overflow) return;
      }
    } else {
      emit(b);
    }
  };
  if (!record(before) || !record(after) || before.t !== after.t) return null;
  walk(before, after);
  return overflow ? null : ops;
}

let jsSockets = new WeakMap();
let jsSnapshots = new WeakMap();
let jsSequence = 0;

function prepareStateFrameJs(ws, msg, encoded) {
  const states = ws && typeof ws === 'object' ? jsSockets.get(ws) : undefined;
  const kind = msg?.t;
  if (!states || !isStateKind(kind) || typeof encoded !== 'string' ||
      (kind === 'm.public' && TERMINAL_PHASES.has(msg.phase))) {
    return { data: encoded, commit: noop };
  }
  let snapshot = jsSnapshots.get(msg);
  if (!snapshot || snapshot.encoded !== encoded) {
    let view = null;
    try { view = JSON.parse(encoded); } catch { /* below */ }
    if (view === null || typeof view !== 'object' || Array.isArray(view)) {
      return { data: encoded, commit: noop, usable: false };
    }
    snapshot = {
      encoded, bytes: Buffer.byteLength(encoded), seq: ++jsSequence, kind, view,
      full: null, transitions: new WeakMap(),
    };
    jsSnapshots.set(msg, snapshot);
  }
  const previous = states.get(kind);
  let delta = null;
  if (previous && previous !== snapshot) {
    delta = snapshot.transitions.get(previous);
    if (delta === undefined) {
      const patch = diffStateJs(previous.view, snapshot.view);
      const data = patch && JSON.stringify({ t: 'm.state', kind, seq: snapshot.seq, base: previous.seq, patch });
      const bytes = data ? Buffer.byteLength(data) : Infinity;
      delta = bytes < snapshot.bytes + FULL_OVERHEAD ? { data, bytes } : null;
      snapshot.transitions.set(previous, delta);
    }
  }
  const data = delta?.data ?? (snapshot.full ??= `{"t":"m.state","kind":"${kind}","seq":${snapshot.seq},"full":${encoded}}`);
  return {
    data,
    commit() {
      states.set(kind, snapshot);
      if (delta) {
        stateDeltaStats.delta++;
        stateDeltaStats.deltaBytes += delta.bytes;
        stateDeltaStats.plainBytesAvoided += snapshot.bytes;
      } else {
        stateDeltaStats.full++;
        stateDeltaStats.fullBytes += snapshot.bytes;
      }
    },
  };
}

// ---- Public Drop-In API (Stronghold-Protocol + Batch Extensions) -------------------------------------------------

/** hello.stateDelta / cluster.bind negotiation (exact Stronghold-Protocol API). */
export function negotiateStateDelta(ws, version) {
  if (!ws || typeof ws !== 'object') return;
  if (usingNative) {
    if (version === STATE_DELTA_VERSION) {
      const id = allocSocketId(ws);
      nativeEngine.enable(id, true);
    } else {
      const id = wsToId.get(ws);
      if (id !== undefined) {
        nativeEngine.enable(id, false);
        socketCleanup.unregister(ws);
        wsToId.delete(ws);
        freeSocketIds.push(id);
      }
    }
    return;
  }
  if (version === STATE_DELTA_VERSION) {
    if (!jsSockets.has(ws)) jsSockets.set(ws, new Map());
  } else {
    jsSockets.delete(ws);
  }
}

/** Ergonomic boolean toggle alias for negotiateStateDelta. */
export function enableStateDelta(ws, enabled = true) {
  negotiateStateDelta(ws, enabled === true || enabled === STATE_DELTA_VERSION ? STATE_DELTA_VERSION : 0);
}

/** @returns {boolean} */
export function stateDeltaEnabled(ws) {
  if (!ws || typeof ws !== 'object') return false;
  return usingNative ? wsToId.has(ws) : jsSockets.has(ws);
}

/** Ergonomic alias for stateDeltaEnabled. */
export const isStateDeltaEnabled = stateDeltaEnabled;

/** Negotiated version for internal identity handover (server/aiTakeover.js). */
export const stateDeltaVersion = (ws) => (stateDeltaEnabled(ws) ? STATE_DELTA_VERSION : undefined);

/** Forget baselines of a socket (full resync). */
export function resetStateDelta(ws) {
  if (!ws || typeof ws !== 'object') return;
  if (usingNative) {
    const id = wsToId.get(ws);
    if (id !== undefined) nativeEngine.resetSocket(id);
    return;
  }
  jsSockets.get(ws)?.clear();
}

/**
 * Reset baselines for a specific socket, or (when called with no arguments) reset all
 * transport state and counters (useful for clean test isolation).
 */
export function resetStateTransport(ws) {
  if (ws !== undefined) {
    resetStateDelta(ws);
    return;
  }
  stateDeltaStats.full = 0;
  stateDeltaStats.delta = 0;
  stateDeltaStats.fullBytes = 0;
  stateDeltaStats.deltaBytes = 0;
  stateDeltaStats.plainBytesAvoided = 0;
  if (usingNative) {
    nativeEngine = new NativeStateDelta(native, 256);
    wsToId = new WeakMap();
    msgToSnap = new WeakMap();
    snapRing = new BigUint64Array(SNAP_RING_SIZE);
    snapRingCursor = 0;
    nextSocketId = 1;
    freeSocketIds.length = 0;
  } else {
    jsSockets = new WeakMap();
    jsSnapshots = new WeakMap();
    jsSequence = 0;
  }
}

/**
 * Prepare a state frame for a single socket (exact Stronghold-Protocol server/stateTransport.js API).
 * @returns {{ data: string, commit: () => void, usable?: false }}
 */
export function prepareStateFrame(ws, msg, encoded) {
  if (!usingNative) return prepareStateFrameJs(ws, msg, encoded);

  const id = ws && typeof ws === 'object' ? wsToId.get(ws) : undefined;
  const kind = msg?.t;
  if (id === undefined || !isStateKind(kind) || typeof encoded !== 'string' ||
      (kind === 'm.public' && TERMINAL_PHASES.has(msg.phase))) {
    return { data: encoded, commit: noop };
  }

  const snap = internNativeSnapshot(msg, kind, encoded);
  if (!snap) return { data: encoded, commit: noop, usable: false };

  singleSockScratch[0] = id;
  const groups = nativeEngine.prepareBatch(kind, snap.snapId, singleSockScratch);
  if (!groups || groups.length === 0) return { data: encoded, commit: noop };

  const g = groups[0];
  const data = g.isPlain ? encoded : g.wire.toString('utf8');
  const wireBytes = g.wire.length;
  const isDelta = g.isDelta;
  const isPlain = g.isPlain;
  const snapId = snap.snapId;
  const plainBytes = snap.bytes;
  let committed = false;

  return {
    data,
    commit() {
      if (committed || isPlain) return;
      committed = true;
      nativeEngine.commit(id, kind, snapId);
      if (isDelta) {
        stateDeltaStats.delta++;
        stateDeltaStats.deltaBytes += wireBytes;
        stateDeltaStats.plainBytesAvoided += plainBytes;
      } else {
        stateDeltaStats.full++;
        stateDeltaStats.fullBytes += plainBytes;
      }
    },
  };
}

/**
 * Prepare a state frame broadcast for a batch of sockets in a single C23 pass.
 * Sockets sharing the same baseline receive one shared delta Buffer/string (OP.FANOUT ready).
 * @param {object[]} sockets
 * @param {object} msg
 * @param {string} encoded
 * @returns {Array<{ data: string, wire: Buffer, isDelta: boolean, isFull: boolean, isPlain: boolean, sockets: object[], commit: () => void }>}
 */
export function prepareStateBatch(sockets, msg, encoded) {
  if (!Array.isArray(sockets) || sockets.length === 0) return [];
  const kind = msg?.t;
  const plainFallback = () => [{
    data: encoded,
    wire: Buffer.from(encoded, 'utf8'),
    isDelta: false,
    isFull: false,
    isPlain: true,
    sockets: sockets.slice(),
    commit: noop,
  }];

  if (!isStateKind(kind) || typeof encoded !== 'string' ||
      (kind === 'm.public' && TERMINAL_PHASES.has(msg.phase))) {
    return plainFallback();
  }

  if (!usingNative) {
    const byData = new Map();
    for (const ws of sockets) {
      const frame = prepareStateFrameJs(ws, msg, encoded);
      if (frame.usable === false) return plainFallback();
      let grp = byData.get(frame.data);
      if (!grp) {
        const isPlain = !stateDeltaEnabled(ws);
        const isDelta = !isPlain && frame.data.includes('"patch":');
        grp = {
          data: frame.data,
          wire: Buffer.from(frame.data, 'utf8'),
          isDelta,
          isFull: !isPlain && !isDelta,
          isPlain,
          sockets: [],
          _commits: [],
          commit() { for (const fn of this._commits) fn(); },
        };
        byData.set(frame.data, grp);
      }
      grp.sockets.push(ws);
      grp._commits.push(frame.commit);
    }
    return [...byData.values()];
  }

  const snap = internNativeSnapshot(msg, kind, encoded);
  if (!snap) return plainFallback();

  const n = sockets.length;
  if (batchSockScratch.length < n) {
    let cap = batchSockScratch.length;
    while (cap < n) cap *= 2;
    batchSockScratch = new Uint32Array(cap);
  }
  const u32 = batchSockScratch;
  let plainSockets = null;
  let enabledWs = null;
  let enabledCount = 0;

  for (let i = 0; i < n; i++) {
    const ws = sockets[i];
    const id = ws && typeof ws === 'object' ? wsToId.get(ws) : undefined;
    if (id === undefined) {
      if (!plainSockets) {
        plainSockets = [];
        enabledWs = sockets.slice(0, enabledCount);
      }
      plainSockets.push(ws);
    } else {
      u32[enabledCount++] = id;
      if (enabledWs) enabledWs.push(ws);
    }
  }
  if (!enabledWs) enabledWs = sockets;

  const out = [];
  if (plainSockets) {
    out.push({
      data: encoded,
      wire: Buffer.from(encoded, 'utf8'),
      isDelta: false,
      isFull: false,
      isPlain: true,
      sockets: plainSockets,
      commit: noop,
    });
  }

  if (enabledCount > 0) {
    const view = u32.subarray(0, enabledCount);
    const groups = nativeEngine.prepareBatch(kind, snap.snapId, view);
    const snapId = snap.snapId;
    const plainBytes = snap.bytes;
    let idToWs = null;
    if (groups.length > 1) {
      idToWs = new Map();
      for (let i = 0; i < enabledCount; i++) idToWs.set(u32[i], enabledWs[i]);
    }
    for (let i = 0; i < groups.length; i++) {
      const g = groups[i];
      let targetWs;
      if (groups.length === 1) {
        targetWs = enabledWs;
      } else {
        targetWs = new Array(g.targets.length);
        for (let j = 0; j < g.targets.length; j++) targetWs[j] = idToWs.get(g.targets[j]);
      }
      const wire = g.wire;
      const wireBytes = wire.length;
      const targetsCopy = g.targets;
      const isPlain = g.isPlain;
      const isDelta = g.isDelta;
      const isFull = g.isFull;
      let decodedStr = isPlain ? encoded : null;
      let committed = false;
      out.push({
        get data() { return decodedStr ?? (decodedStr = wire.toString('utf8')); },
        wire,
        isDelta,
        isFull,
        isPlain,
        sockets: targetWs,
        commit() {
          if (committed || isPlain) return;
          committed = true;
          for (let j = 0; j < targetsCopy.length; j++) {
            nativeEngine.commit(targetsCopy[j], kind, snapId);
            if (isDelta) {
              stateDeltaStats.delta++;
              stateDeltaStats.deltaBytes += wireBytes;
              stateDeltaStats.plainBytesAvoided += plainBytes;
            } else {
              stateDeltaStats.full++;
              stateDeltaStats.fullBytes += plainBytes;
            }
          }
        },
      });
    }
  }
  return out;
}
