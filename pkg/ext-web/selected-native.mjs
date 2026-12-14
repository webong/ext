import { createPortPeer, PeerError } from './index.mjs';
import { object, validName } from './selected-contract.mjs';

const hostPattern = /^[a-z0-9_]+(?:\.[a-z0-9_]+)*$/;
const callerPattern = /^[a-zA-Z0-9][a-zA-Z0-9._:@-]{0,127}$/;
const maxCallMs = 5000;

function validateCall(value) {
  if (!object(value) || !Number.isSafeInteger(value.deadline_ms) || !Object.hasOwn(value, 'input')) {
    throw new PeerError('invalid', 'Invalid native call');
  }
  return value;
}

/** Connect from the extension background to a locally configured native host. */
export function connectSelectedNativePeer({
  runtime = globalThis.browser?.runtime ?? globalThis.chrome?.runtime,
  hostName, caller, methods, peer, onClose,
} = {}) {
  if (typeof runtime?.connectNative !== 'function') {
    throw new PeerError('unsupported', 'Native Messaging is unavailable');
  }
  if (typeof hostName !== 'string' || hostName.length > 255 || !hostPattern.test(hostName)
    || typeof caller !== 'string' || !callerPattern.test(caller)
    || typeof peer?.call !== 'function' || typeof peer?.revokeCaller !== 'function'
    || !Array.isArray(methods) || methods.length > 256 || !methods.includes('capabilities')
    || new Set(methods).size !== methods.length || !methods.every(validName)) {
    throw new PeerError('invalid', 'Invalid selected native peer configuration');
  }

  const handlers = Object.create(null);
  for (const method of methods) {
    handlers[method] = {
      validateInput: validateCall,
      validateOutput: value => value === undefined ? null : value,
      async handle({ deadline_ms: deadline, input }, { signal }) {
        const remaining = deadline - Date.now();
        if (remaining <= 0) throw new PeerError('timeout', 'Native call expired');
        const timeout = AbortSignal.timeout(Math.min(maxCallMs, remaining));
        try {
          const value = await peer.call(method, input, { caller, signal: AbortSignal.any([signal, timeout]) });
          if (timeout.aborted) throw new PeerError('timeout', 'Native call expired');
          return value;
        } catch (error) {
          if (timeout.aborted) throw new PeerError('timeout', 'Native call expired');
          throw error;
        }
      },
    };
  }

  let port;
  try {
    port = runtime.connectNative(hostName);
  } catch {
    throw new PeerError('unavailable', 'Could not connect to the configured native host');
  }
  const connection = createPortPeer({
    port, methods: handlers, timeoutMs: maxCallMs,
    onClose() {
      try { Promise.resolve(peer.revokeCaller(caller)).catch(() => {}); }
      finally { onClose?.(); }
    },
  });
  return { close: connection.close };
}
