import test from 'node:test';
import assert from 'node:assert/strict';
import { createUserscriptRegistry, createUserscriptHub, connectUserscript } from './userscripts.mjs';

test('userscript registry authorizes changes and repairs native registrations', async () => {
  const data = new Map(); const installed = new Map(); const approvals = [];
  const storage = { async get(key) { return { [key]: data.get(key) }; }, async set(values) { for (const [key, value] of Object.entries(values)) data.set(key, value); } };
  const native = { async getScripts() { return [...installed.values()]; }, async register(scripts) { for (const script of scripts) installed.set(script.id, script); }, async update(scripts) { for (const script of scripts) installed.set(script.id, script); }, async unregister({ ids }) { for (const id of ids) installed.delete(id); } };
  let registry;
  registry = createUserscriptRegistry({ native, storage, namespace: 'reader', prepare: input => ({ id: input.id, revision: input.revision, enabled: input.enabled, registration: { id: registry.registrationId(input.id), matches: ['https://example.com/*'] } }), authorize: action => approvals.push(action) });
  await registry.install({ id: 'highlight', revision: 'a', enabled: true });
  assert.equal(installed.size, 1);
  await assert.rejects(registry.install({ id: 'highlight', revision: 'a', enabled: true }), { code: 'conflict' });
  await registry.setEnabled('highlight', false); assert.equal(installed.size, 0);
  await registry.update({ id: 'highlight', revision: 'b', enabled: true }); assert.equal(installed.size, 1);
  installed.clear(); assert.deepEqual(await registry.reconcile(), { restored: 1, removed: 0 });
  assert.equal(installed.size, 1);
  await registry.remove('highlight'); assert.equal(installed.size, 0);
  assert.deepEqual(approvals, ['install', 'update', 'update', 'remove']);
});

test('userscript plans cannot use a foreign registration ID', async () => {
  const registry = createUserscriptRegistry({ native: { getScripts: async () => [], register: async () => {}, update: async () => {}, unregister: async () => {} }, storage: { get: async () => ({}), set: async () => {} }, namespace: 'a', prepare: () => ({ id: 'script', revision: 'a', enabled: true, registration: { id: 'foreign' } }), authorize: async () => {} });
  await assert.rejects(registry.install({}), { code: 'invalid' });
});

function ports(tabId) {
  const event = () => { const set = new Set(); return { addListener: run => set.add(run), removeListener: run => set.delete(run), fire: value => { for (const run of [...set]) run(value); } }; };
  const ends = [0, 1].map(() => ({ onMessage: event(), onDisconnect: event() }));
  ends.forEach((end, index) => {
    const other = ends[1 - index];
    end.postMessage = message => { const copy = structuredClone(message); queueMicrotask(() => other.onMessage.fire(copy)); };
    end.disconnect = () => other.onDisconnect.fire();
  });
  ends[0].sender = { tab: { id: tabId } };
  return ends;
}

test('a hub calls the actions of an authorized userscript', async () => {
  const events = [];
  const hub = createUserscriptHub({ channel: 'example', authorize: id => id === 'reader', onEvent: event => { events.push(event.type); }, timeoutMs: 20 });
  const [port, page] = ports(3);
  hub.attach(port);
  await assert.rejects(hub.call('reader', 3, 'sum'), { code: 'unavailable' });
  const script = connectUserscript({ port: page, channel: 'example', scriptId: 'reader', actions: {
    sum: ({ a, b }) => a + b, fail() { throw new Error('no page'); }, hang: () => new Promise(() => {}),
  } });
  await new Promise(setImmediate);
  assert.deepEqual(hub.describe('reader', 3), { connected: true, actions: ['fail', 'hang', 'sum'] });
  assert.equal(await hub.call('reader', 3, 'sum', { a: 2, b: 3 }), 5);
  await assert.rejects(hub.call('reader', 3, 'fail'), { code: 'operation_failed', message: 'no page' });
  await assert.rejects(hub.call('reader', 3, 'toString'), { code: 'unsupported' });
  await assert.rejects(hub.call('reader', 3, 'hang'), { code: 'timeout' });
  assert.equal(hub.describe('reader', 4).connected, false);
  script.emit('changed', { to: 1 });
  await new Promise(setImmediate);
  const waiting = hub.call('reader', 3, 'hang');
  script.close();
  await assert.rejects(waiting, { code: 'closed' });
  assert.deepEqual(events, ['connected', 'registered', 'event', 'disconnected']);

  const [otherPort, otherPage] = ports(3);
  hub.attach(otherPort);
  connectUserscript({ port: otherPage, channel: 'example', scriptId: 'stranger' });
  await new Promise(setImmediate);
  assert.equal(hub.describe('stranger', 3).connected, false);
  hub.close();
});
