import test from 'node:test';
import assert from 'node:assert/strict';
import { createPortPeer, PeerError } from './index.mjs';
import { connectSelectedNativePeer } from './selected-native.mjs';

function event() {
  const listeners = new Set();
  return {
    addListener: listener => listeners.add(listener),
    removeListener: listener => listeners.delete(listener),
    emit(value) { for (const listener of [...listeners]) listener(value); },
  };
}

function fixture(t, peer) {
  const name = 'org.example.selected_browser';
  const extensionPort = { onMessage: event(), onDisconnect: event() };
  const nativePort = { onMessage: event(), onDisconnect: event() };
  function disconnect() {
    extensionPort.onDisconnect.emit();
    nativePort.onDisconnect.emit();
  }
  extensionPort.disconnect = nativePort.disconnect = disconnect;
  extensionPort.postMessage = value => queueMicrotask(() => nativePort.onMessage.emit(value));
  nativePort.postMessage = value => queueMicrotask(() => extensionPort.onMessage.emit(value));
  const extension = connectSelectedNativePeer({
    runtime: { connectNative(host) { assert.equal(host, name); return extensionPort; } },
    hostName: name,
    caller: 'reviewed-host',
    methods: ['capabilities', 'document.describe'],
    peer,
  });
  const native = createPortPeer({ port: nativePort });
  t.after(() => extension.close());
  return native;
}

test('native connection uses its reviewed caller and advertised operations', async t => {
  let callerRevoked;
  const native = fixture(t, {
    async call(method, input, { caller, signal }) {
      assert.equal(method, 'document.describe');
      assert.equal(caller, 'reviewed-host');
      assert.equal(signal.aborted, false);
      assert.deepEqual(input, { caller: 'claimed-host' });
      return { selected: true };
    },
    revokeCaller(caller) { callerRevoked = caller; },
  });
  const input = { input: { caller: 'claimed-host' }, deadline_ms: Date.now() + 1000 };
  assert.deepEqual(await native.call('document.describe', input), { selected: true });
  await assert.rejects(native.call('network.install', input), { code: 'unsupported' });
  native.close();
  await Promise.resolve();
  assert.equal(callerRevoked, 'reviewed-host');
});

test('expired native messages never reach the selected tab', async t => {
  let calls = 0;
  const native = fixture(t, {
    call() { calls++; },
    revokeCaller() {},
  });
  await assert.rejects(native.call('document.describe', { input: {}, deadline_ms: 1 }), { code: 'timeout' });
  await assert.rejects(native.call('document.describe', { input: {} }), { code: 'invalid' });
  assert.equal(calls, 0);
});

test('native deadline and disconnect abort selected document delivery', async t => {
  const entered = Promise.withResolvers();
  const disconnected = Promise.withResolvers();
  let calls = 0;
  const native = fixture(t, {
    call(_method, _input, { signal }) {
      calls++;
      if (calls === 2) entered.resolve();
      return new Promise((_, reject) => {
        const finish = () => {
          if (calls === 2) disconnected.resolve();
          reject(new PeerError('cancelled', 'aborted by selected peer'));
        };
        if (signal.aborted) finish();
        else signal.addEventListener('abort', finish, { once: true });
      });
    },
    revokeCaller() {},
  });
  await assert.rejects(native.call('document.describe', { input: {}, deadline_ms: Date.now() + 100 }), { code: 'timeout' });
  const pending = native.call('document.describe', { input: {}, deadline_ms: Date.now() + 5000 });
  await entered.promise;
  native.close();
  await assert.rejects(pending, { code: 'closed' });
  await disconnected.promise;
});
