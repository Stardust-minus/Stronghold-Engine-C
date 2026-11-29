// js/index.js — Public entry for stronghold-engine-c
export { loadNative, nativeAvailable, nativeLoadError } from './native.js';
export {
  createBackend,
  resolveMode,
  NativeBattle,
  NativeGrid,
  DIR_CODE,
  DMG_TYPE_CODE,
  HEIGHT_CODE,
  BUILD_CODE,
  PASS_CODE,
  TERRAIN_CODE,
  SPECIAL_CODE,
  PRIO_CODE,
} from './backend.js';
export { f64Bits, sameF64Bits, runShadowDiff } from './diff.js';
