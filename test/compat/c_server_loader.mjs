// Drop-in Node.js ESM loader hook that redirects upstream JS tests' `startServer()`
// calls to our pure-C23 `stronghold_server` binary so upstream HTTP, WebSocket, Lobby,
// Matchmaking, Spectator, Reconnect, and real-Chrome UI E2E tests run directly against C23.
//
// Usage:
//   C_BIN=/path/to/stronghold_server SP_UPSTREAM_DIR=/path/to/repo \
//     node --import ./test/compat/c_server_loader.mjs --test <upstream-test.js>

import { registerHooks } from 'node:module';
import path from 'node:path';
import { pathToFileURL } from 'node:url';

const SHIM_URL = pathToFileURL(path.resolve(import.meta.dirname, 'c_server_shim.mjs')).href;

registerHooks({
  resolve(specifier, context, nextResolve) {
    const resolved = nextResolve(specifier, context);
    if (
      resolved?.url &&
      resolved.url.endsWith('/server/index.js') &&
      !resolved.url.includes('c_server_shim') &&
      !(context.parentURL && context.parentURL.includes('c_server_shim'))
    ) {
      return {
        url: `${SHIM_URL}?orig=${encodeURIComponent(resolved.url)}`,
        shortCircuit: true,
      };
    }
    return resolved;
  },
});
