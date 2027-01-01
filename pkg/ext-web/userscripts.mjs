import { PeerError } from './index.mjs';

const identifier = value => {
  if (typeof value !== 'string' || !/^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$/.test(value)) throw new PeerError('invalid', 'Invalid userscript ID');
  return value;
};
const encode = value => value.replaceAll('_', '_5f').replaceAll('.', '_2e');

/** Browser-native userscript registration around caller-reviewed plans. */
export function createUserscriptRegistry({ native, storage, namespace, prepare, authorize, onChange } = {}) {
  if (!native?.getScripts || !native?.register || !native?.update || !native?.unregister || !storage?.get || !storage?.set || typeof prepare !== 'function' || typeof authorize !== 'function') throw new PeerError('invalid', 'Userscript registry dependencies are incomplete');
  const scope = identifier(namespace);
  const prefix = `ext-us-${scope.length}-${encode(scope)}-`;
  const key = `ext.web.userscripts.${scope}.v1`;
  const registrationId = id => {
    const result = prefix + encode(identifier(id));
    if (result.length > 128) throw new PeerError('invalid', 'Registration ID too long');
    return result;
  };
  const valid = value => {
    if (!value || typeof value !== 'object' || typeof value.revision !== 'string' || !value.revision || typeof value.enabled !== 'boolean' || !value.registration || value.registration.id !== registrationId(value.id)) throw new PeerError('invalid', 'Invalid userscript registration plan');
    return structuredClone(value);
  };
  let queue = Promise.resolve();
  const serialize = work => { const result = queue.then(work, work); queue = result.catch(() => {}); return result; };
  const read = async () => {
    const raw = (await storage.get(key))[key];
    if (raw === undefined) return {};
    if (!raw || typeof raw !== 'object' || Array.isArray(raw)) throw new PeerError('invalid', 'Invalid userscript catalog');
    const records = {};
    for (const [id, value] of Object.entries(raw)) { const plan = valid(value); if (id !== plan.id) throw new PeerError('invalid', 'Userscript ID mismatch'); records[id] = plan; }
    return records;
  };
  const write = records => storage.set({ [key]: records });
  const changed = (type, plan) => onChange?.(type, structuredClone(plan));
  return {
    registrationId,
    availability: async () => { try { await native.getScripts(); return true; } catch { return false; } },
    list: () => serialize(async () => Object.values(await read()).sort((a, b) => a.id.localeCompare(b.id))),
    install: value => serialize(async () => {
      const plan = valid(await prepare(value)); const records = await read();
      if (records[plan.id]) throw new PeerError('conflict', 'Userscript already installed');
      await authorize('install', plan); if (plan.enabled) await native.register([plan.registration]);
      records[plan.id] = plan; await write(records); await changed('installed', plan); return structuredClone(plan);
    }),
    update: value => serialize(async () => {
      const plan = valid(await prepare(value)); const records = await read(); const previous = records[plan.id];
      if (!previous) throw new PeerError('unavailable', 'Userscript not installed');
      await authorize('update', plan, previous);
      if (previous.enabled && plan.enabled) await native.update([plan.registration]);
      else if (previous.enabled) await native.unregister({ ids: [registrationId(plan.id)] });
      else if (plan.enabled) await native.register([plan.registration]);
      records[plan.id] = plan; await write(records); await changed('updated', plan); return structuredClone(plan);
    }),
    setEnabled: (id, enabled) => serialize(async () => {
      identifier(id); if (typeof enabled !== 'boolean') throw new PeerError('invalid', 'Enabled must be boolean');
      const records = await read(); const previous = records[id]; if (!previous) throw new PeerError('unavailable', 'Userscript not installed');
      if (previous.enabled === enabled) return structuredClone(previous);
      const plan = { ...previous, enabled }; await authorize('update', plan, previous);
      if (enabled) await native.register([plan.registration]); else await native.unregister({ ids: [registrationId(id)] });
      records[id] = plan; await write(records); await changed(enabled ? 'enabled' : 'disabled', plan); return structuredClone(plan);
    }),
    remove: id => serialize(async () => {
      identifier(id); const records = await read(); const previous = records[id]; if (!previous) throw new PeerError('unavailable', 'Userscript not installed');
      await authorize('remove', previous); if (previous.enabled) await native.unregister({ ids: [registrationId(id)] });
      delete records[id]; await write(records); await changed('removed', previous);
    }),
    reconcile: () => serialize(async () => {
      const records = await read(); const actual = await native.getScripts();
      const expected = Object.values(records).filter(plan => plan.enabled);
      const wanted = new Set(expected.map(plan => plan.registration.id));
      const present = new Set(actual.map(item => item.id));
      const orphans = [...present].filter(id => id.startsWith(prefix) && !wanted.has(id));
      const missing = expected.filter(plan => !present.has(plan.registration.id));
      if (orphans.length) await native.unregister({ ids: orphans });
      if (missing.length) await native.register(missing.map(plan => plan.registration));
      return { restored: missing.length, removed: orphans.length };
    }),
  };
}

const connectionId = value => typeof value === 'string' && /^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$/.test(value);
const plain = value => value !== null && typeof value === 'object' && !Array.isArray(value);
const connectionTab = value => Number.isSafeInteger(value) && value >= 0;

/**
 * Calls to and events from running userscripts, over the ports of `runtime.onUserScriptConnect`.
 * `authorize(scriptId, tabId, port)` decides whether a port speaks for the script it names.
 */
export function createUserscriptHub({ channel, authorize, onEvent, timeoutMs = 10_000 }) {
  if (typeof channel !== 'string' || !channel || typeof authorize !== 'function') throw new PeerError('invalid', 'A channel and an authorization are required');
  const connections = new Map();
  const cleanups = new Set();
  let sequence = 0;
  const key = (id, tabId) => `${tabId}:${id}`;
  const emit = event => { try { Promise.resolve(onEvent?.(event)).catch(() => {}); } catch { /* the listener's own error */ } };

  function drop(connection) {
    if (connections.get(connection.key) !== connection) return;
    connections.delete(connection.key);
    for (const call of connection.calls.values()) call.reject(new PeerError('closed', 'Userscript disconnected'));
    emit({ type: 'disconnected', id: connection.id, tabId: connection.tabId });
  }

  function find(id, tabId) {
    if (!connectionId(id) || !connectionTab(tabId)) throw new PeerError('invalid', 'Invalid userscript target');
    return connections.get(key(id, tabId));
  }

  return {
    attach(port) {
      const tabId = port?.sender?.tab?.id;
      if (!connectionTab(tabId)) throw new PeerError('invalid', 'The port has no tab');
      let connection;
      const receive = message => {
        if (!plain(message) || message.channel !== channel || !connectionId(message.scriptId)) return;
        if (!connection) {
          if (authorize(message.scriptId, tabId, port) !== true) return;
          connection = { id: message.scriptId, tabId, key: key(message.scriptId, tabId), port, actions: [], calls: new Map() };
          const previous = connections.get(connection.key);
          if (previous) drop(previous);
          connections.set(connection.key, connection);
          emit({ type: 'connected', id: connection.id, tabId });
        }
        if (connections.get(connection.key) !== connection || message.scriptId !== connection.id) return;
        if (message.type === 'registered') {
          connection.actions = Array.isArray(message.actions) ? [...new Set(message.actions.filter(connectionId))].sort().slice(0, 256) : [];
          emit({ type: 'registered', id: connection.id, tabId, actions: [...connection.actions] });
        } else if (message.type === 'event' && connectionId(message.name) && plain(message.data)) {
          emit({ type: 'event', id: connection.id, tabId, name: message.name, data: message.data });
        } else if (message.type === 'result') {
          const call = connection.calls.get(message.requestId);
          if (typeof message.error === 'string') call?.reject(new PeerError('operation_failed', message.error));
          else call?.resolve(message.result);
        }
      };
      const detach = () => {
        if (!cleanups.delete(detach)) return;
        port.onMessage.removeListener(receive);
        port.onDisconnect.removeListener(detach);
        if (connection) drop(connection);
      };
      cleanups.add(detach);
      port.onMessage.addListener(receive);
      port.onDisconnect.addListener(detach);
      return detach;
    },
    describe(id, tabId) {
      const connection = find(id, tabId);
      return { connected: Boolean(connection), actions: [...connection?.actions ?? []] };
    },
    async call(id, tabId, action, input = {}) {
      const connection = find(id, tabId);
      if (!connectionId(action) || !plain(input)) throw new PeerError('invalid', 'Invalid userscript action');
      if (!connection) throw new PeerError('unavailable', 'The userscript is not running in this tab');
      if (!connection.actions.includes(action)) throw new PeerError('unsupported', 'The userscript has no such action');
      const requestId = String(++sequence);
      let timer;
      try {
        return await new Promise((resolve, reject) => {
          timer = setTimeout(() => reject(new PeerError('timeout', 'The userscript did not answer')), timeoutMs);
          connection.calls.set(requestId, { resolve, reject });
          connection.port.postMessage({ channel, type: 'call', requestId, action, input });
        });
      } finally {
        clearTimeout(timer);
        connection.calls.delete(requestId);
      }
    },
    close() { for (const detach of [...cleanups]) detach(); },
  };
}

/** The userscript's end, over the port `runtime.connect()` returns in its world. */
export function connectUserscript({ port, channel, scriptId, actions = {} }) {
  if (!port?.postMessage || typeof channel !== 'string' || !channel || !connectionId(scriptId)
    || Object.entries(actions).some(([name, run]) => !connectionId(name) || typeof run !== 'function')) {
    throw new PeerError('invalid', 'Invalid userscript connection');
  }
  const send = message => port.postMessage({ channel, scriptId, ...message });
  const receive = async message => {
    if (message?.channel !== channel || message.type !== 'call') return;
    let answer;
    try {
      if (!Object.hasOwn(actions, message.action)) throw new Error('Unknown action');
      answer = { result: await actions[message.action](message.input) };
    } catch (error) {
      answer = { error: error instanceof Error ? error.message : 'Action failed' };
    }
    try { send({ type: 'result', requestId: message.requestId, ...answer }); } catch { /* the extension is gone */ }
  };
  port.onMessage.addListener(receive);
  send({ type: 'registered', actions: Object.keys(actions) });
  return {
    emit(name, data = {}) { send({ type: 'event', name, data }); },
    close() { port.onMessage.removeListener(receive); port.disconnect?.(); },
  };
}
