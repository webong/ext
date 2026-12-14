import { createPortPeer, PeerError } from './index.mjs';
import { CONTRACT, DOCUMENT_PORT, validName } from './selected-contract.mjs';

const receivers = new WeakMap();
const identity = value => value;
const documentNonce = () => [...crypto.getRandomValues(new Uint8Array(16))]
  .map(byte => byte.toString(16).padStart(2, '0')).join('');

function localExtension(runtime, sender) {
  return sender?.id === runtime.id && !sender.tab;
}

/** Install the isolated-world receiver of a packaged, reviewed content entry. */
export function createSelectedDocument({ runtime, document, scripts = {}, createOperations } = {}) {
  const window = document?.defaultView;
  if (!runtime?.id || !runtime.onConnect || !runtime.onMessage || !window || window.top !== window) {
    throw new PeerError('unavailable', 'A top-level extension content context is required');
  }
  if (receivers.has(document)) return receivers.get(document);
  const approved = new Map(Object.entries(scripts));
  for (const [id, run] of approved) {
    if (!validName(id) || typeof run !== 'function') throw new PeerError('invalid', 'Invalid packaged script');
  }

  let nonce = documentNonce();
  const connections = new Set();
  const origin = () => window.location.origin;
  const onMessage = (message, sender, answer) => {
    if (nonce && localExtension(runtime, sender) && message?.version === CONTRACT && message.type === 'probe') {
      answer({ version: CONTRACT, nonce, origin: origin() });
    }
  };
  const onConnect = port => {
    if (port.name !== DOCUMENT_PORT) return;
    if (!nonce || !localExtension(runtime, port.sender) || connections.size >= 8) {
      port.disconnect();
      return;
    }

    let bound;
    let operations;
    let peer;
    const methods = {
      'document.bind': {
        validateInput: identity, validateOutput: identity,
        handle(input) {
          if (bound || !nonce || input?.nonce !== nonce || input.origin !== origin()) {
            throw new PeerError('stale', 'Document changed before selection');
          }
          operations = createOperations?.();
          const scriptIDs = input.scripts.filter(id => approved.has(id));
          const available = new Set(operations?.capabilities ?? []);
          available.add('document.describe');
          if (scriptIDs.length) available.add('script.run');
          bound = {
            scriptIDs: new Set(scriptIDs),
            methods: new Set(input.methods.filter(name => available.has(name))),
          };
          return { origin: origin(), methods: [...bound.methods] };
        },
      },
      'document.invoke': {
        validateInput: identity, validateOutput: identity,
        async handle(value, { signal }) {
          if (!nonce || !bound) throw new PeerError('stale', 'Document selection is closed');
          if (!bound.methods.has(value?.operation)) throw new PeerError('unsupported', 'Operation was not granted for this document');
          const input = value.input;
          if (value.operation === 'document.describe') return { origin: origin(), title: document.title.slice(0, 512) };
          if (value.operation === 'script.run') {
            if (!bound.scriptIDs.has(input.script)) throw new PeerError('denied', 'Packaged script was not granted');
            return await approved.get(input.script)(input.input, { signal, document }) ?? null;
          }
          const run = operations?.methods?.[value.operation];
          if (typeof run !== 'function') throw new PeerError('unsupported', 'Operation unavailable');
          return await run(input, { signal }) ?? null;
        },
      },
    };
    let closed = false;
    peer = createPortPeer({
      port, methods, onClose() {
        closed = true;
        connections.delete(peer);
        operations?.close?.();
      },
    });
    if (!closed) connections.add(peer);
  };
  const pagehide = () => {
    nonce = undefined;
    for (const peer of connections) peer.close();
  };
  const pageshow = () => { nonce ??= documentNonce(); };
  runtime.onMessage.addListener(onMessage);
  runtime.onConnect.addListener(onConnect);
  window.addEventListener('pagehide', pagehide);
  window.addEventListener('pageshow', pageshow);
  const receiver = {
    close() {
      pagehide();
      runtime.onMessage.removeListener(onMessage);
      runtime.onConnect.removeListener(onConnect);
      window.removeEventListener('pagehide', pagehide);
      window.removeEventListener('pageshow', pageshow);
      receivers.delete(document);
    },
  };
  receivers.set(document, receiver);
  return receiver;
}
