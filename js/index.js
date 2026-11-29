// js/index.js — Public entry for stronghold-engine-c
export { loadNative, nativeAvailable, nativeLoadError } from './native.js';
export {
  createBackend,
  resolveMode,
  NativeBattle,
  NativeGrid,
  NativePool,
  NativeStateDelta,
  NativeLobby,
  DIR_CODE,
  DMG_TYPE_CODE,
  HEIGHT_CODE,
  BUILD_CODE,
  PASS_CODE,
  TERRAIN_CODE,
  SPECIAL_CODE,
  PRIO_CODE,
} from './backend.js';
export { createWasmBackend, WasmBattle, WasmGrid } from './wasm.js';
export { f64Bits, sameF64Bits, runShadowDiff } from './diff.js';
export * as detmathAdapter from './adapters/detmath.js';
export * as gridAdapter from './adapters/grid.js';
export * as stateTransportAdapter from './adapters/stateTransport.js';
export * as lobbyAdapter from './adapters/lobby.js';
