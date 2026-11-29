// js/adapters/lobby.js — Production drop-in accelerator wrapper around C23 NativeLobby + C23 SIMD/SWAR net stack
// Provides automatic safe JS fallback when the native addon is unavailable.

import { loadNative } from '../native.js';
import { NativeLobby } from '../backend.js';

const native = loadNative();
export const usingNative = !!(
  native &&
  typeof native.lobbyCreate === 'function' &&
  typeof native.wsMaskInplace === 'function' &&
  typeof native.utf8Valid === 'function' &&
  typeof native.netInspectFrame === 'function' &&
  typeof native.jsonHashIgnoreServerNow === 'function'
);

export const ROOM_MODE = Object.freeze({ SOLO: 0, COOP: 1 });
export const DIFFICULTY = Object.freeze({ FUNNY: 0, NORMAL: 1, HARD: 2, ABYSS: 3 });

const MODE_MAP = Object.freeze({ solo: 0, coop: 1 });
const DIFF_MAP = Object.freeze({ FUNNY: 0, NORMAL: 1, HARD: 2, ABYSS: 3, funny: 0, normal: 1, hard: 2, abyss: 3 });
const CODE_ALPHABET = 'ABCDEFGHJKLMNPQRSTUVWXYZ';

const COMPRESSIBLE_TYPES = new Set([
  'm.public', 'm.private', 'm.state', 'm.result', 'b.start', 'b.snap',
  'room.list', 'room.state', 'catalog.data', 'history.list',
]);
const HEAVY_TYPES = new Set([
  'room.create', 'room.join', 'room.start', 'match.join', 'match.start',
  'b.submit', 'b.verify', 'history.list', 'replay.get',
]);
const TERMINAL_PHASES = new Set(['RESULT', 'ENDED']);

function toBytes(input) {
  if (Buffer.isBuffer(input)) return input;
  if (input instanceof Uint8Array) return input;
  if (typeof input === 'string') return Buffer.from(input, 'utf8');
  throw new TypeError('Expected Buffer, Uint8Array, or string');
}

// ---- Network Packet Stack Drop-In Accelerators -------------------------------------------------------------------

/** In-place RFC 6455 WebSocket XOR masking/unmasking (C23 AVX2/SWAR or JS fallback). */
export function wsMaskInplace(buf, maskKey) {
  const bytes = toBytes(buf);
  const key = maskKey >>> 0;
  if (usingNative) {
    native.wsMaskInplace(bytes, key);
    return bytes;
  }
  const m0 = (key >>> 24) & 0xff;
  const m1 = (key >>> 16) & 0xff;
  const m2 = (key >>> 8) & 0xff;
  const m3 = key & 0xff;
  const mask = [m0, m1, m2, m3];
  for (let i = 0; i < bytes.length; i++) bytes[i] ^= mask[i & 3];
  return bytes;
}

/** Strict RFC 3629 UTF-8 validation (C23 AVX2/SWAR or TextDecoder fatal fallback). */
const fatalUtf8Decoder = new TextDecoder('utf-8', { fatal: true });
export function utf8Valid(buf) {
  const bytes = toBytes(buf);
  if (usingNative) return native.utf8Valid(bytes);
  try {
    fatalUtf8Decoder.decode(bytes);
    return true;
  } catch {
    return false;
  }
}

/** Single-pass zero-alloc JSON frame inspector (type, compressible, heavy, state kind, terminal). */
export function inspectFrame(buf) {
  const bytes = toBytes(buf);
  if (usingNative) return native.netInspectFrame(bytes);
  const validUtf8 = utf8Valid(bytes);
  if (!validUtf8) {
    return {
      validUtf8: false, validObject: false, type: null,
      isCompressible: false, isHeavy: false, isStateKind: false, isTerminalPublic: false,
    };
  }
  let obj = null;
  try { obj = JSON.parse(Buffer.from(bytes.buffer, bytes.byteOffset, bytes.byteLength).toString('utf8')); } catch { /* ignore */ }
  const validObject = obj !== null && typeof obj === 'object' && !Array.isArray(obj);
  const type = validObject && typeof obj.t === 'string' ? obj.t : null;
  const isStateKind = type === 'm.public' || type === 'm.private';
  return {
    validUtf8: true,
    validObject,
    type,
    isCompressible: type !== null && COMPRESSIBLE_TYPES.has(type),
    isHeavy: type !== null && HEAVY_TYPES.has(type),
    isStateKind,
    isTerminalPublic: type === 'm.public' && typeof obj.phase === 'string' && TERMINAL_PHASES.has(obj.phase),
  };
}

/** 64-bit hash of a UTF-8 JSON object ignoring top-level `"serverNow"` (avoids double JSON.stringify). */
export function jsonHashIgnoreServerNow(buf) {
  const bytes = toBytes(buf);
  if (usingNative) return native.jsonHashIgnoreServerNow(bytes);
  let str = Buffer.from(bytes.buffer, bytes.byteOffset, bytes.byteLength).toString('utf8');
  try {
    const obj = JSON.parse(str);
    if (obj && typeof obj === 'object' && !Array.isArray(obj) && Object.hasOwn(obj, 'serverNow')) {
      const copy = { ...obj };
      delete copy.serverNow;
      str = JSON.stringify(copy);
    }
  } catch { /* hash raw */ }
  let h = 0xcbf29ce484222325n;
  for (let i = 0; i < str.length; i++) {
    h ^= BigInt(str.charCodeAt(i) & 0xff);
    h = (h * 0x100000001b3n) & 0xffffffffffffffffn;
  }
  return h;
}

export const net = Object.freeze({
  wsMaskInplace,
  utf8Valid,
  inspectFrame,
  jsonHashIgnoreServerNow,
});

// ---- Coop Lobby Accelerator --------------------------------------------------------------------------------------

export class LobbyAccelerator {
  constructor({ initialSessions = 256, initialRooms = 64 } = {}) {
    this._native = usingNative ? new NativeLobby(native, initialSessions, initialRooms) : null;
    // JS fallback state
    this._sessions = [];
    this._rooms = [];
    this._codeSeq = 0;
  }

  get isNative() { return this._native !== null; }

  /** Register an online player session; returns session index (>= 0) or negative on error. */
  registerSession(playerId, name, addrHash = 0, nowMs = Date.now()) {
    if (this._native) {
      return this._native.registerSession(String(playerId), String(name), addrHash >>> 0, nowMs);
    }
    const idx = this._sessions.length;
    this._sessions.push({
      sessionIdx: idx,
      playerId: String(playerId),
      name: String(name),
      addrHash: addrHash >>> 0,
      lastSeenMs: nowMs,
    });
    return idx;
  }

  /** Create a solo or coop room hosted by `hostIdx`. Returns `{ roomIdx, err, code }`. */
  createRoom(hostIdx, opts = {}, nowMs = Date.now()) {
    const mode = typeof opts.mode === 'string' ? (MODE_MAP[opts.mode.toLowerCase()] ?? 1) : (opts.mode ?? 1);
    const difficulty = typeof opts.difficulty === 'string' ? (DIFF_MAP[opts.difficulty] ?? 0) : (opts.difficulty ?? 0);
    const capacity = opts.capacity ?? 4;
    const listed = !!opts.listed;

    if (this._native) {
      return this._native.createRoom(hostIdx | 0, { mode, difficulty, capacity, listed }, nowMs);
    }
    const host = this._sessions[hostIdx];
    if (!host) return { roomIdx: -1, err: 2, code: null };
    let v = this._codeSeq++;
    let code = '';
    for (let i = 0; i < 4; i++) {
      code = CODE_ALPHABET[v % CODE_ALPHABET.length] + code;
      v = Math.floor(v / CODE_ALPHABET.length);
    }
    const roomIdx = this._rooms.length;
    this._rooms.push({
      roomIdx, code, hostIdx, hostName: host.name, mode, difficulty,
      capacity, listed, humans: 1, filled: 1, createdAt: nowMs,
    });
    return { roomIdx, err: 0, code };
  }

  /** Emit listed public rooms wire JSON (`{"t":"room.list","rooms":[...]}`). */
  listRoomsJson() {
    if (this._native) return this._native.listRoomsJson();
    const rooms = this._rooms
      .filter((r) => r.listed && r.capacity >= 8)
      .slice(0, 50)
      .map((r) => ({
        code: r.code,
        hostName: r.hostName,
        difficulty: r.difficulty,
        humans: r.humans,
        filled: r.filled,
        capacity: r.capacity,
      }));
    return JSON.stringify({ t: 'room.list', rooms });
  }

  /** Convenience helper returning the parsed room list object. */
  listRooms() {
    return JSON.parse(this.listRoomsJson());
  }

  /** Emit presence wire JSON (`{"t":"presence.state",...}`). */
  emitPresenceJson(seq = 1, nowMs = Date.now()) {
    if (this._native) return this._native.emitPresenceJson(seq, nowMs);
    return JSON.stringify({
      t: 'presence.state',
      seq,
      online: this._sessions.length,
      rooms: this._rooms.length,
      serverNow: nowMs,
    });
  }
}

export function createLobbyAccelerator(opts = {}) {
  return new LobbyAccelerator(opts);
}
