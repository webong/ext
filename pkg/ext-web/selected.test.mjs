import test from 'node:test';
import assert from 'node:assert/strict';
import { createSelectedDocument, createSelectedTabPeer, selectedExtensionMethods } from './selected.mjs';

function event() {
  const listeners = new Set();
  return {
    addListener: listener => listeners.add(listener),
    removeListener: listener => listeners.delete(listener),
    emit: (...args) => { for (const listener of [...listeners]) listener(...args); },
  };
}

function channels(name, sender) {
  const end = () => ({ name, onMessage: event(), onDisconnect: event() });
  const background = end();
  const content = { ...end(), sender };
  let open = true;
  const disconnect = () => {
    if (!open) return;
    open = false;
    queueMicrotask(() => {
      background.onDisconnect.emit();
      content.onDisconnect.emit();
    });
  };
  for (const [from, to] of [[background, content], [content, background]]) {
    from.disconnect = disconnect;
    from.postMessage = message => queueMicrotask(() => {
      if (open) to.onMessage.emit(structuredClone(message));
    });
  }
  return { background, content };
}

function fixture() {
  const origin = 'https://example.test:8443';
  const sender = { id: 'extension-id', url: 'extension://extension-id/background.html' };
  const documents = new Map();
  const installed = new Map();
  const storage = {};
  const state = { allowed: true, networkAllowed: true, reviewed: true };
  const errors = [];
  function createDocument(tabId, title, options) {
    const window = Object.assign(new EventTarget(), { location: { origin } });
    window.top = window;
    const document = { defaultView: window, title, count: 0 };
    const runtime = { id: sender.id, onMessage: event(), onConnect: event() };
    const receiver = createSelectedDocument({
      runtime, document, scripts: { increment: by => (document.count += by) }, ...options,
    });
    documents.set(tabId, { runtime, document, receiver });
    return document;
  }
  const browser = {
    tabs: {
      onRemoved: event(), onReplaced: event(),
      async get(id) { return documents.has(id) ? { url: origin + '/' } : {}; },
      async sendMessage(id, message, options) {
        assert.equal(options.frameId, 0);
        let reply;
        documents.get(id)?.runtime.onMessage.emit(message, sender, value => { reply = value; });
        return reply;
      },
      connect(id, options) {
        assert.equal(options.frameId, 0);
        const { background, content } = channels(options.name, sender);
        queueMicrotask(() => documents.get(id)?.runtime.onConnect.emit(content));
        return background;
      },
    },
    webNavigation: {
      onCommitted: event(), onBeforeNavigate: event(),
      async getFrame({ tabId, frameId }) {
        assert.equal(frameId, 0);
        return documents.has(tabId) ? { url: origin + '/' } : null;
      },
    },
    permissions: {
      onRemoved: event(),
      async contains({ origins, permissions }) {
        if (origins) {
          assert.deepEqual(origins, ['https://example.test/*']);
          return state.allowed;
        }
        return permissions.includes('declarativeNetRequest') && state.networkAllowed;
      },
    },
    storage: {
      local: {
        async get(key) { return { [key]: structuredClone(storage[key]) }; },
        async set(values) { Object.assign(storage, structuredClone(values)); },
      },
    },
    declarativeNetRequest: {
      async getSessionRules() { return [...installed.values()]; },
      async updateSessionRules({ removeRuleIds, addRules = [] }) {
        for (const id of removeRuleIds) installed.delete(id);
        for (const rule of addRules) installed.set(rule.id, rule);
      },
      async isRegexSupported({ regex }) { return { isSupported: Boolean(new RegExp(regex)) }; },
    },
  };
  const caller = 'extension:approved';
  const create = overrides => createSelectedTabPeer({
    browser, networkNamespace: 'tests',
    networkRules: { blocked: { id: 9900, pathname: '/sample.js', resourceTypes: ['script'] } },
    authorize: identity => state.reviewed && identity === caller, onError: error => errors.push(error), ...overrides,
  });
  const select = {
    tabId: 3, origin, caller, scripts: ['increment'], rules: ['blocked'],
    methods: ['document.describe', 'script.run', 'network.install', 'network.remove', 'unknown'],
  };
  return { createDocument, create, select, installed, browser, origin, caller, state, storage, errors };
}

test('selection negotiates capabilities and confines packaged scripts to the reviewed caller and document', async t => {
  const { createDocument, create, select, origin, caller, state } = fixture();
  const target = createDocument(3, 'Target');
  const control = createDocument(4, 'Control');
  const peer = create();
  t.after(() => peer.close());
  const grant = await peer.select(select);
  const { handle } = grant;
  assert.deepEqual(grant.methods, ['document.describe', 'script.run', 'network.install', 'network.remove']);
  assert.deepEqual(await peer.call('capabilities', { handle }, { caller }), { version: grant.version, methods: grant.methods });

  const method = selectedExtensionMethods(peer)['selected.call'];
  const request = method.validateInput({ version: grant.version, operation: 'document.describe', input: { handle } });
  assert.deepEqual(await method.handle(request, { peer: { id: 'approved' } }), { origin, title: 'Target' });
  await assert.rejects(method.handle(request, { peer: { id: 'unapproved' } }), { code: 'denied' });
  await assert.rejects(peer.call('unknown', { handle }, { caller }), { code: 'unsupported' });
  await assert.rejects(peer.call('script.run', { handle, script: 'unreviewed' }, { caller }), { code: 'denied' });
  assert.equal(await peer.call('script.run', { handle, script: 'increment', input: 2 }, { caller }), 2);
  assert.equal(target.count, 2);
  assert.equal(control.count, 0);

  state.reviewed = false;
  await assert.rejects(peer.call('document.describe', { handle }, { caller }), { code: 'denied' });
  state.reviewed = true;
  await peer.revokeCaller(caller);
  await assert.rejects(peer.call('document.describe', { handle }, { caller }), { code: 'stale' });
});

test('a same-origin replacement during selection cannot inherit the probe', async t => {
  const { create, createDocument, browser, select } = fixture();
  createDocument(3, 'Original');
  const connect = browser.tabs.connect;
  browser.tabs.connect = (id, options) => {
    createDocument(id, 'Replacement');
    return connect(id, options);
  };
  const peer = create();
  t.after(() => peer.close());
  await assert.rejects(peer.select(select), { code: 'stale' });
});

test('navigation and permission removal release document ports and tab-scoped session rules', async t => {
  const { create, createDocument, select, browser, installed, caller, state, errors } = fixture();
  createDocument(3, 'Target');
  const peer = create();
  t.after(() => peer.close());
  const { handle } = await peer.select(select);
  await peer.call('network.install', { handle, rule: 'blocked' }, { caller });
  const { condition } = installed.get(9900);
  assert.deepEqual(condition.tabIds, [3]);
  assert.deepEqual(condition.resourceTypes, ['script']);
  const regex = new RegExp(condition.regexFilter);
  assert.equal(regex.test('https://example.test:8443/sample.js?fixture=1'), true);
  assert.equal(regex.test('https://example.test:8443/sample.js.gz'), false);
  assert.equal(regex.test('https://example.test:8444/sample.js'), false);

  browser.webNavigation.onBeforeNavigate.emit({ tabId: 3, frameId: 1 });
  assert.deepEqual(installed.get(9900).condition.tabIds, [3]);
  browser.webNavigation.onBeforeNavigate.emit({ tabId: 3, frameId: 0 });
  await peer.revoke(handle);
  assert.equal(installed.size, 0);
  await assert.rejects(peer.call('network.install', { handle, rule: 'blocked' }, { caller }), { code: 'stale' });

  createDocument(3, 'Replacement');
  const next = await peer.select(select);
  state.allowed = false;
  browser.permissions.onRemoved.emit({ origins: ['https://example.test/*'] });
  await assert.rejects(peer.call('document.describe', { handle: next.handle }, { caller }), { code: 'stale' });
  assert.deepEqual(errors, []);
});

test('rule recovery clears only its namespace and capability negotiation respects denied permissions', async t => {
  const { create, createDocument, select, installed, storage, caller, state } = fixture();
  createDocument(3, 'Target');
  installed.set(9900, { id: 9900 });
  installed.set(10000, { id: 10000 });
  storage['ext.web.sessionRuleOwners.v1'] = { 9900: 'tests', 10000: 'another-feature' };
  state.networkAllowed = false;
  const peer = create();
  t.after(() => peer.close());
  const { handle, methods } = await peer.select(select);
  assert.deepEqual(methods, ['document.describe', 'script.run']);
  assert.deepEqual([...installed.keys()], [10000]);
  await assert.rejects(peer.call('network.install', { handle, rule: 'blocked' }, { caller }), { code: 'unsupported' });
});

test('failed session rule cleanup leaves document and script capabilities available', async t => {
  const { create, createDocument, select, installed, storage, caller, browser, errors } = fixture();
  createDocument(3, 'Target');
  installed.set(9900, { id: 9900 });
  storage['ext.web.sessionRuleOwners.v1'] = { 9900: 'tests' };
  browser.declarativeNetRequest.getSessionRules = async () => { throw new Error('Rule backend unavailable'); };
  const peer = create();
  t.after(() => peer.close());
  const { handle, methods } = await peer.select(select);
  assert.deepEqual(methods, ['document.describe', 'script.run']);
  assert.equal((await peer.call('document.describe', { handle }, { caller })).title, 'Target');
  assert.ok(errors.length > 0);
});

test('pagehide aborts a running script and a restored document requires a new handle', async t => {
  const { create, createDocument, select, caller } = fixture();
  const began = Promise.withResolvers();
  const stopped = Promise.withResolvers();
  const document = createDocument(3, 'Target', {
    scripts: { wait: (_input, { signal }) => {
      signal.addEventListener('abort', () => stopped.resolve(), { once: true });
      began.resolve();
      return stopped.promise;
    } },
  });
  const peer = create();
  t.after(() => peer.close());
  const selected = await peer.select({ ...select, scripts: ['wait'] });
  const running = peer.call('script.run', { handle: selected.handle, script: 'wait' }, { caller });
  await began.promise;
  document.defaultView.dispatchEvent(new Event('pagehide'));
  await assert.rejects(running, { code: 'stale' });
  await stopped.promise;
  document.defaultView.dispatchEvent(new Event('pageshow'));
  await peer.revoke(selected.handle);
  const restored = await peer.select(select);
  assert.notEqual(restored.handle, selected.handle);
});
