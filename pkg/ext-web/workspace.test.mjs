import test from 'node:test';
import assert from 'node:assert/strict';
import { createScopedStorage, createScriptRegistry, createRuleRegistry } from './workspace.mjs';

function storage() {
  const data = new Map();
  return { data, async get(keys) { return Object.fromEntries((Array.isArray(keys) ? keys : [keys]).map(key => [key, data.get(key)])); }, async set(values) { for (const [key, value] of Object.entries(values)) data.set(key, value); }, async remove(keys) { for (const key of keys) data.delete(key); } };
}

test('scoped storage separates namespaces and detaches values', async () => {
  const area = storage(); const a = createScopedStorage({ storage: area, namespace: 'alpha' }); const b = createScopedStorage({ storage: area, namespace: 'beta' });
  await a.set({ value: { n: 1 } });
  assert.deepEqual(await b.get(['value']), { value: null });
  const fetched = await a.get(['value']); fetched.value.n = 2;
  assert.deepEqual(await a.get(['value']), { value: { n: 1 } });
  await a.remove(['value']); assert.deepEqual(await a.get(['value']), { value: null });
  await assert.rejects(a.set({ '../bad': true }), { code: 'invalid' });
});

test('content scripts use collision-free scoped IDs and packaged files', async () => {
  const registered = []; const removed = [];
  const registry = createScriptRegistry({ namespace: 'a.b', assetPrefix: 'assets/a.b/', scripting: { registerContentScripts: async scripts => registered.push(...scripts), unregisterContentScripts: async request => removed.push(...request.ids) } });
  assert.notEqual(registry.id('a.b'), registry.id('a_2eb'));
  const { register } = registry;
  const id = await register({ id: 'main', matches: ['https://example.com/*'], files: ['assets/a.b/main.js'] });
  assert.equal(registered[0].id, id); await registry.unregister(['main']); assert.deepEqual(removed, [id]);
  await assert.rejects(registry.register({ id: 'bad', matches: ['https://example.com/*'], files: ['other/main.js'] }), { code: 'invalid' });
});

test('content-script batches preserve exclusions and validate before browser mutation', async () => {
  const calls = [];
  const registry = createScriptRegistry({ namespace: 'reader', assetPrefix: 'assets/reader/', scripting: {
    registerContentScripts: async scripts => calls.push(scripts), unregisterContentScripts: async () => {},
  } });
  const ids = await registry.registerMany([
    { id: 'main', matches: ['https://example.com/*'], excludeMatches: ['https://example.com/private/*'], files: ['assets/reader/main.js'] },
    { id: 'extra', matches: ['https://example.org/*'], files: ['assets/reader/extra.js'] },
  ]);
  assert.equal(calls.length, 1);
  assert.deepEqual(calls[0].map(script => script.id), ids);
  assert.deepEqual(calls[0][0].excludeMatches, ['https://example.com/private/*']);
  await assert.rejects(registry.registerMany([
    { id: 'one', matches: ['https://example.com/*'], files: ['assets/reader/one.js'] },
    { id: 'two', matches: ['https://example.com/*'], files: ['outside/two.js'] },
  ]), { code: 'invalid' });
  await assert.rejects(registry.registerMany([
    { id: 'same', matches: ['https://example.com/*'], files: ['assets/reader/one.js'] },
    { id: 'same', matches: ['https://example.com/*'], files: ['assets/reader/two.js'] },
  ]), { code: 'invalid' });
  assert.equal(calls.length, 1);
});

test('network rules cannot cross namespace ownership', async () => {
  const area = storage(); const calls = []; const network = { getDynamicRules: async () => [], updateDynamicRules: async request => calls.push(request) };
  const a = createRuleRegistry({ network, storage: area, namespace: 'a' }); const b = createRuleRegistry({ network, storage: area, namespace: 'b' });
  await a.install([{ id: 3, condition: {}, action: {} }]);
  await assert.rejects(b.install([{ id: 3 }]), { code: 'denied' });
  await assert.rejects(b.remove([3]), { code: 'denied' });
  await a.remove([3]); assert.equal(calls.length, 2);
});

test('network rule update rolls back when ownership storage fails', async () => {
  const area = { async get() { return {}; }, async set() { throw new Error('disk full'); } };
  const calls = []; const network = { getDynamicRules: async () => [{ id: 7, action: { type: 'allow' } }], updateDynamicRules: async request => calls.push(request) };
  const rules = createRuleRegistry({ network, storage: area, namespace: 'a' });
  await assert.rejects(rules.install([{ id: 7, action: { type: 'block' } }]), /disk full/);
  assert.deepEqual(calls[1].addRules, [{ id: 7, action: { type: 'allow' } }]);
});

test('a registry lists its own rules, and a check stops a change after the read', async () => {
  const saved = {};
  let rules = [{ id: 7, action: { type: 'allow' } }];
  const storage = { get: async key => ({ [key]: saved[key] }), set: async values => { Object.assign(saved, structuredClone(values)); } };
  const network = {
    getDynamicRules: async () => rules,
    updateDynamicRules: async ({ removeRuleIds, addRules = [] }) => { rules = [...rules.filter(rule => !removeRuleIds.includes(rule.id)), ...addRules]; },
  };
  const registry = createRuleRegistry({ network, storage, namespace: 'one' });
  const check = () => { throw new Error('moved'); };
  await assert.rejects(registry.install([{ id: 1 }], { check }), /moved/);
  assert.deepEqual(await registry.list(), []);
  await registry.install([{ id: 1 }]);
  await createRuleRegistry({ network, storage, namespace: 'two' }).install([{ id: 2 }]);
  await assert.rejects(registry.remove([1], { check }), /moved/);
  assert.deepEqual(await registry.list(), [{ id: 1 }]);
});
