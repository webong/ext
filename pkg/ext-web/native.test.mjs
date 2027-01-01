import test from 'node:test';
import assert from 'node:assert/strict';
import { createExtensionCatalog, createExtensionManager, createTabMessenger, createReaderView } from './native.mjs';

function event() { const listeners = new Set(); return { addListener: x => listeners.add(x), removeListener: x => listeners.delete(x), emit: value => { for (const listener of listeners) listener(value); }, count: () => listeners.size }; }

test('extension inventory filters browser items and disposes change listeners', async () => {
  const enabled = event(); const uninstalled = event();
  const items = [{ id: 'b', name: 'B', version: '1', enabled: true, type: 'extension' }, { id: 'theme', name: 'Theme', enabled: true, type: 'theme' }, { id: 'a', name: 'A', enabled: false, type: 'extension' }];
  const catalog = createExtensionCatalog({ getAll: async () => items, get: async id => items.find(item => item.id === id), onEnabled: enabled, onUninstalled: uninstalled });
  assert.deepEqual((await catalog.list()).map(item => item.id), ['a', 'b']);
  assert.equal((await catalog.describe('b')).name, 'B');
  await assert.rejects(catalog.describe('../bad'), { code: 'invalid' });
  const changes = []; const stop = catalog.watch(change => changes.push(change));
  enabled.emit(items[0]); uninstalled.emit('a');
  assert.deepEqual(changes.map(change => change.type), ['enabled', 'uninstalled']);
  stop(); assert.equal(enabled.count(), 0); assert.equal(uninstalled.count(), 0);
});

test('extension manager invokes browser operations synchronously and preserves browser decisions', async () => {
  const calls = [];
  const manager = createExtensionManager({
    setEnabled(id, enabled) { calls.push(['setEnabled', id, enabled]); return Promise.resolve(); },
    uninstall(id, options) { calls.push(['uninstall', id, options]); return Promise.reject(new Error('user cancelled')); },
    getPermissionWarningsById(id) { calls.push(['warnings', id]); return Promise.resolve(['Read tabs']); },
  });
  const enabled = manager.setEnabled('guest@example.org', false);
  assert.deepEqual(calls, [['setEnabled', 'guest@example.org', false]]);
  await enabled;
  assert.deepEqual(await manager.permissionWarnings('guest@example.org'), ['Read tabs']);
  await assert.rejects(manager.uninstall('guest@example.org'), /user cancelled/);
  assert.deepEqual(calls[2], ['uninstall', 'guest@example.org', { showConfirmDialog: true }]);
  assert.throws(() => manager.setEnabled('../bad', true), { code: 'invalid' });
  assert.throws(() => manager.setEnabled('guest@example.org', 1), { code: 'invalid' });
  assert.throws(() => createExtensionManager({}).uninstall('guest@example.org'), { code: 'unavailable' });
});

test('tab messaging retries only a declared missing receiver on an HTTP page', async () => {
  let calls = 0; let attached = 0;
  const messenger = createTabMessenger({
    tabs: { get: async () => ({ url: 'https://example.com/' }), sendMessage: async () => { if (++calls === 1) throw new Error('missing'); return { ok: true }; } },
    attach: async () => { attached++; }, isMissingReceiver: error => error.message === 'missing',
  });
  assert.deepEqual(await messenger.send(3, { action: 'ping' }), { ok: true });
  assert.equal(calls, 2); assert.equal(attached, 1);
  await assert.rejects(messenger.send(-1, {}), { code: 'invalid' });
  await assert.rejects(messenger.send(3, { data: 'x'.repeat(1024 * 1024) }), { code: 'too_large' });
});

test('tab messaging refuses attachment on browser pages and unrelated errors', async () => {
  let attached = 0;
  const protectedTab = createTabMessenger({ tabs: { get: async () => ({ url: 'chrome://extensions' }), sendMessage: async () => { throw new Error('missing'); } }, attach: async () => { attached++; }, isMissingReceiver: () => true });
  await assert.rejects(protectedTab.send(1, {}), { code: 'denied' }); assert.equal(attached, 0);
  const unrelated = createTabMessenger({ tabs: { get: async () => ({ url: 'https://example.com/' }), sendMessage: async () => { throw new Error('other'); } }, attach: async () => { attached++; }, isMissingReceiver: error => error.message === 'missing' });
  await assert.rejects(unrelated.send(1, {}), /other/); assert.equal(attached, 0);
});

test('Reader View changes only the tab that still qualifies', async () => {
  const tab = { isArticle: true, isInReaderMode: false };
  let toggles = 0;
  const tabs = {
    get: async () => ({ ...tab }),
    async toggleReaderMode() {
      toggles++;
      const enabled = !tab.isInReaderMode;
      Object.assign(tab, { isArticle: false, isInReaderMode: false });
      setTimeout(() => Object.assign(tab, { isArticle: true, isInReaderMode: enabled }), 20);
    },
  };
  const reader = createReaderView({ tabs, timeoutMs: 1_000 });
  await assert.rejects(reader.set(1, true, { check() { throw new Error('moved'); } }), /moved/);
  assert.equal(toggles, 0);
  assert.deepEqual(await reader.set(1, true), { available: true, enabled: true });
  assert.deepEqual(await reader.set(1, true), { available: true, enabled: true });
  assert.deepEqual(await reader.set(1, false), { available: true, enabled: false });
  assert.equal(toggles, 2);
  tab.isArticle = false;
  await assert.rejects(reader.set(1, true), { code: 'unavailable' });
  assert.throws(() => createReaderView({ tabs: { get() {} } }), { code: 'unavailable' });
});
