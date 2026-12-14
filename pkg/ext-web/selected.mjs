import { createPortPeer, PeerError } from './index.mjs';
import { createTabMessenger } from './native.mjs';
import { createSelectedNetwork } from './selected-network.mjs';
import { CONTRACT, DOCUMENT_PORT, httpOrigin, object, originPermission, validName } from './selected-contract.mjs';

export { createSelectedDocument } from './selected-document.mjs';
export { CONTRACT as selectedTabContract } from './selected-contract.mjs';

const networkOperations = ['network.install', 'network.remove'];
const callerName = value => typeof value === 'string' && /^[A-Za-z0-9][A-Za-z0-9._:@-]{0,127}$/.test(value);

function names(values) {
  if (!Array.isArray(values) || values.length > 32 || !values.every(validName)) {
    throw new PeerError('invalid', 'Expected a bounded list of approved names');
  }
  return [...new Set(values)];
}

function aborted(signal) {
  if (signal?.aborted) throw new PeerError('cancelled', 'Call cancelled');
}

/** Run in a trusted extension background context. Selection is a local operation. */
export function createSelectedTabPeer({ browser, receiverFile, authorize, networkRules, networkNamespace, leaseMs = 600000, onError } = {}) {
  const { tabs, webNavigation, permissions, scripting } = browser ?? {};
  if (!tabs?.connect || !tabs.onRemoved || !webNavigation?.getFrame || !webNavigation.onCommitted || !permissions?.contains || !permissions.onRemoved) {
    throw new PeerError('unavailable', 'Selected tab APIs are unavailable');
  }
  if (typeof authorize !== 'function' || !Number.isSafeInteger(leaseMs) || leaseMs < 1 || leaseMs > 1800000
    || (receiverFile !== undefined && (typeof receiverFile !== 'string' || !/^[\w.-]+(\/[\w.-]+)*\.js$/.test(receiverFile) || receiverFile.includes('..')))) {
    throw new PeerError('invalid', 'Invalid selected tab configuration');
  }
  const messenger = createTabMessenger({ tabs });
  const network = createSelectedNetwork(browser, networkNamespace, networkRules);
  const grants = new Map();
  const removers = [];
  let closed = false;

  const report = error => { try { onError?.(error); } catch {} };
  function retire(grant) {
    if (grant.cleanup) return grant.cleanup;
    clearTimeout(grant.timer);
    grant.controller.abort();
    grant.connection?.close();
    grant.cleanup = Promise.resolve(network?.release(grant)).then(() => {
      grants.delete(grant.handle);
    }).catch(() => {
      grant.cleanup = undefined;
      throw new PeerError('unavailable', 'Selected tab resource cleanup failed');
    });
    return grant.cleanup;
  }

  function watch(event, listener) {
    if (!event) return;
    event.addListener(listener);
    removers.push(() => event.removeListener(listener));
  }

  function invalidateTab(tabId) {
    for (const grant of grants.values()) if (grant.tabId === tabId) void retire(grant).catch(report);
  }

  const navigation = ({ tabId, frameId }) => { if (frameId === 0) invalidateTab(tabId); };
  watch(webNavigation.onBeforeNavigate, navigation);
  watch(webNavigation.onCommitted, navigation);
  watch(tabs.onRemoved, invalidateTab);
  watch(tabs.onReplaced, (_added, removed) => invalidateTab(removed));
  watch(permissions.onRemoved, () => {
    for (const grant of grants.values()) void retire(grant).catch(report);
  });
  void network?.recover().catch(report);

  async function checkPage(grant) {
    if (grant.controller.signal.aborted) throw new PeerError('stale', 'Document selection has expired or was revoked');
    if (!await permissions.contains({ origins: [originPermission(grant.origin)] })) {
      void retire(grant).catch(report);
      throw new PeerError('denied', 'Selected origin permission is missing');
    }
    let frame;
    try { frame = await webNavigation.getFrame({ tabId: grant.tabId, frameId: 0 }); }
    catch { /* The tab or document may have closed. */ }
    let origin;
    try { origin = httpOrigin(frame?.url); } catch { /* Restricted or missing page. */ }
    if (grant.controller.signal.aborted || origin !== grant.origin
      || (grant.documentId && frame?.documentId !== grant.documentId)) {
      void retire(grant).catch(report);
      throw new PeerError('stale', 'The selected document changed');
    }
    return frame;
  }

  async function checkCaller(caller, operation, grant, signal) {
    if (!callerName(caller) || (grant && caller !== grant.caller)) throw new PeerError('denied', 'Caller does not own this selection');
    aborted(signal);
    const selection = grant && { tabId: grant.tabId, origin: grant.origin };
    if (await authorize(caller, operation, selection, { signal }) !== true) throw new PeerError('denied', 'Caller is not approved');
    aborted(signal);
  }

  async function select({ tabId, origin, caller, methods = ['document.describe'], scripts = [], rules = [] } = {}) {
    if (closed) throw new PeerError('closed', 'Selected tab peer is closed');
    if (!Number.isSafeInteger(tabId) || tabId < 0 || origin !== httpOrigin(origin)) throw new PeerError('invalid', 'An exact tab and HTTP(S) origin are required');
    methods = names(methods);
    scripts = names(scripts);
    rules = names(rules);
    if (!callerName(caller)) throw new PeerError('denied', 'Caller is not approved');
    if (grants.size >= 32) throw new PeerError('too_large', 'Too many active document selections');
    if ([...grants.values()].some(grant => grant.tabId === tabId)) throw new PeerError('denied', 'Revoke the previous selection for this tab first');

    const grant = { handle: crypto.randomUUID(), tabId, origin, caller, rules: new Set(rules), controller: new AbortController() };
    grants.set(grant.handle, grant);
    grant.timer = setTimeout(() => void retire(grant).catch(report), leaseMs);
    const signal = grant.controller.signal;
    try {
      await checkCaller(caller, 'select', grant, signal);
      const frame = await checkPage(grant);
      grant.documentId = frame.documentId;
      const target = grant.documentId ? { documentId: grant.documentId } : { frameId: 0 };
      const probe = () => messenger.send(tabId, { version: CONTRACT, type: 'probe' }, target).catch(() => null);
      let receiver = await probe();
      if (!receiver && receiverFile && scripting?.executeScript) {
        await checkPage(grant);
        const injection = grant.documentId ? { documentIds: [grant.documentId] } : { frameIds: [0] };
        try { await scripting.executeScript({ target: { tabId, ...injection }, files: [receiverFile] }); }
        catch (cause) { throw new PeerError('unavailable', 'Cannot load the reviewed document receiver', { cause }); }
        receiver = await probe();
      }
      if (receiver?.version !== CONTRACT || receiver.origin !== origin || typeof receiver.nonce !== 'string') {
        throw new PeerError('unavailable', 'Reviewed document receiver is unavailable');
      }
      await checkPage(grant);
      const port = tabs.connect(tabId, { name: DOCUMENT_PORT, ...target });
      grant.connection = createPortPeer({ port, onClose: () => {
        if (!signal.aborted) void retire(grant).catch(report);
      } });
      const bound = await grant.connection.call('document.bind', {
        nonce: receiver.nonce, origin, scripts, methods: methods.filter(name => !networkOperations.includes(name)),
      }, { signal });
      if (bound?.origin !== origin || !Array.isArray(bound.methods)) throw new PeerError('stale', 'The selected document changed');
      const offered = new Set(bound.methods);
      if (network && methods.some(name => networkOperations.includes(name)) && await network.available(rules)) {
        try {
          await network.recover();
          for (const name of networkOperations) offered.add(name);
        } catch (error) { report(error); }
      }
      await checkPage(grant);
      grant.methods = methods.filter(name => offered.has(name));
      grant.scripts = scripts;
      return { version: CONTRACT, handle: grant.handle, tabId, origin, methods: [...grant.methods] };
    } catch (error) {
      await retire(grant).catch(report);
      if (error instanceof PeerError) throw error;
      throw new PeerError('unavailable', 'Could not select the document');
    }
  }

  return {
    select,
    async call(operation, input, { caller, signal } = {}) {
      if (closed) throw new PeerError('closed', 'Selected tab peer is closed');
      if (!object(input) || !validName(operation)) throw new PeerError('invalid', 'An operation and input object are required');
      if (operation === 'capabilities' && input.handle === undefined) {
        await checkCaller(caller, operation, undefined, signal);
        return { version: CONTRACT, methods: ['capabilities'] };
      }
      if (!callerName(caller)) throw new PeerError('denied', 'Caller is not approved');
      if (typeof input.handle !== 'string' || input.handle.length > 64) throw new PeerError('invalid', 'A document handle is required');
      const grant = grants.get(input.handle);
      if (!grant?.methods || grant.controller.signal.aborted) throw new PeerError('stale', 'Document selection has expired or was revoked');
      await checkCaller(caller, operation, grant, signal);
      await checkPage(grant);
      aborted(signal);

      if (operation === 'capabilities') return { version: CONTRACT, methods: [...grant.methods] };
      if (!grant.methods.includes(operation)) throw new PeerError('unsupported', 'Operation is unavailable for this selection');
      const { handle, ...parameters } = input;
      if (operation === 'script.run' && !grant.scripts.includes(parameters.script)) throw new PeerError('denied', 'Packaged script was not granted');

      if (networkOperations.includes(operation)) {
        const result = await network.apply(grant, operation, parameters.rule, async () => {
          await checkPage(grant);
          aborted(signal);
        });
        if (grant.controller.signal.aborted) throw new PeerError('stale', 'Document selection has expired or was revoked');
        aborted(signal);
        return result;
      }
      const combined = signal ? AbortSignal.any([signal, grant.controller.signal]) : grant.controller.signal;
      try { return await grant.connection.call('document.invoke', { operation, input: parameters }, { signal: combined }); }
      catch (error) {
        if (grant.controller.signal.aborted) throw new PeerError('stale', 'Document selection has expired or was revoked');
        throw error;
      }
    },
    async revoke(handle) {
      const grant = grants.get(handle);
      if (grant) await retire(grant);
    },
    async revokeCaller(caller) {
      await Promise.all([...grants.values()].filter(grant => grant.caller === caller).map(retire));
    },
    async close() {
      closed = true;
      for (const remove of removers.splice(0)) remove();
      await Promise.all([...grants.values()].map(retire));
    },
  };
}

/** Offer the selected tab contract from an existing extension peer host. */
export function selectedExtensionMethods(peer) {
  return {
    'selected.call': {
      validateInput(value) {
        if (value?.version !== CONTRACT || !validName(value.operation) || !object(value.input)) {
          throw new PeerError('invalid', 'Invalid selected tab call');
        }
        return value;
      },
      validateOutput: value => value,
      handle(value, { peer: connection, signal }) {
        if (!connection.id) throw new PeerError('denied', 'Extension caller is unavailable');
        return peer.call(value.operation, value.input, { caller: `extension:${connection.id}`, signal });
      },
    },
  };
}
