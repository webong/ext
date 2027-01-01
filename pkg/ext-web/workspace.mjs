import { PeerError } from './index.mjs';

const id = value => {
  if (typeof value !== 'string' || !/^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$/.test(value)) throw new PeerError('invalid', 'Invalid identifier');
  return value;
};
const object = value => value && typeof value === 'object' && !Array.isArray(value);
const clone = value => structuredClone(value);
const queues = new WeakMap();
const serialize = (storage, operation) => {
  const previous = queues.get(storage) ?? Promise.resolve();
  const result = previous.then(operation, operation);
  queues.set(storage, result.catch(() => {}));
  return result;
};

/** Isolated keys within one browser storage area. */
export function createScopedStorage({ storage, namespace }) {
  if (!storage?.get || !storage?.set) throw new PeerError('unavailable', 'Storage API unavailable');
  const prefix = `ext.web.${id(namespace)}.`;
  return {
    async get(keys) {
      if (!Array.isArray(keys) || keys.length > 256) throw new PeerError('invalid', 'Invalid storage keys');
      const names = keys.map(id); const raw = await storage.get(names.map(key => prefix + key));
      return Object.fromEntries(names.map(key => [key, raw[prefix + key] === undefined ? null : clone(raw[prefix + key])]));
    },
    async set(values) {
      if (!object(values) || Object.keys(values).length > 256) throw new PeerError('invalid', 'Invalid storage values');
      const names = Object.keys(values).map(id);
      await storage.set(Object.fromEntries(names.map(key => [prefix + key, clone(values[key])])));
    },
    async remove(keys) {
      if (!storage.remove) throw new PeerError('unavailable', 'Storage removal unavailable');
      if (!Array.isArray(keys) || keys.length > 256) throw new PeerError('invalid', 'Invalid storage keys');
      await storage.remove(keys.map(key => prefix + id(key)));
    },
  };
}

/** Owns packaged content-script registrations in one extension namespace. */
export function createScriptRegistry({ scripting, namespace, assetPrefix }) {
  if (!scripting?.registerContentScripts || !scripting?.unregisterContentScripts) throw new PeerError('unavailable', 'Scripting API unavailable');
  const scope = id(namespace);
  if (typeof assetPrefix !== 'string' || !assetPrefix.endsWith('/') || assetPrefix.startsWith('/') || assetPrefix.includes('..')) throw new PeerError('invalid', 'Invalid asset prefix');
  const scriptId = key => {
    const encode = value => value.replaceAll('_', '_5f').replaceAll('.', '_2e');
    const result = `ext-${scope.length}-${encode(scope)}-${encode(id(key))}`;
    if (result.length > 128) throw new PeerError('invalid', 'Scoped script ID too long');
    return result;
  };
  const files = values => {
    if (!Array.isArray(values) || !values.length || values.some(file => typeof file !== 'string' || !file.startsWith(assetPrefix) || file.includes('..') || /[:?#\\]/.test(file))) throw new PeerError('invalid', 'Script file is outside asset prefix');
    return values;
  };
  const registration = spec => {
    if (!object(spec) || !Array.isArray(spec.matches) || !spec.matches.length || spec.matches.some(match => typeof match !== 'string' || !match)) throw new PeerError('invalid', 'Invalid script matches');
    if (spec.excludeMatches !== undefined && (!Array.isArray(spec.excludeMatches) || spec.excludeMatches.some(match => typeof match !== 'string' || !match))) throw new PeerError('invalid', 'Invalid script exclusions');
    return {
      id: scriptId(spec.id), matches: [...spec.matches], js: files(spec.files),
      ...(spec.excludeMatches === undefined ? {} : { excludeMatches: [...spec.excludeMatches] }),
      runAt: spec.runAt ?? 'document_idle', allFrames: spec.allFrames === true,
      world: spec.world ?? 'ISOLATED', persistAcrossSessions: spec.persistAcrossSessions !== false,
    };
  };
  const registerMany = async specs => {
    if (!Array.isArray(specs) || !specs.length || specs.length > 256) throw new PeerError('invalid', 'Invalid script batch');
    const registrations = specs.map(registration);
    const ids = registrations.map(item => item.id);
    if (new Set(ids).size !== ids.length) throw new PeerError('invalid', 'Duplicate script ID');
    await scripting.registerContentScripts(registrations);
    return ids;
  };
  return {
    id: scriptId,
    async register(spec) {
      const [registeredId] = await registerMany([spec]); return registeredId;
    },
    registerMany,
    async unregister(keys) {
      if (!Array.isArray(keys) || !keys.length || keys.length > 256) throw new PeerError('invalid', 'Invalid script IDs');
      await scripting.unregisterContentScripts({ ids: keys.map(scriptId) });
    },
  };
}

/** Durable rule ownership for independent features sharing one extension. */
export function createRuleRegistry({ network, storage, namespace, scope = 'dynamic' }) {
  if (scope !== 'dynamic' && scope !== 'session') throw new PeerError('invalid', 'Invalid network rule scope');
  const session = scope === 'session';
  const update = session ? network?.updateSessionRules?.bind(network) : network?.updateDynamicRules?.bind(network);
  const get = session ? network?.getSessionRules?.bind(network) : network?.getDynamicRules?.bind(network);
  if (!update || !get || !storage?.get || !storage?.set) throw new PeerError('unavailable', 'Network rules or storage unavailable');
  const owner = id(namespace); const key = session ? 'ext.web.sessionRuleOwners.v1' : 'ext.web.networkOwners.v1';
  const read = async () => { const raw = (await storage.get(key))[key]; return object(raw) ? { ...raw } : {}; };
  const ruleIds = values => {
    if (!Array.isArray(values) || !values.length || values.some(value => !Number.isSafeInteger(value) || value <= 0) || new Set(values).size !== values.length) throw new PeerError('invalid', 'Invalid rule IDs');
    return values;
  };
  async function removeOwned(owners, ids, check) {
    if (!ids.length) return [];
    const previous = (await get()).filter(rule => ids.includes(rule.id));
    await check?.();
    if (!session || previous.length) await update({ removeRuleIds: ids });
    for (const ruleId of ids) delete owners[ruleId];
    try { await storage.set({ [key]: owners }); }
    catch (error) {
      if (!session) await update({ removeRuleIds: ids, addRules: previous });
      throw error;
    }
    return ids;
  }
  return {
    /** The browser's rules that this namespace owns. */
    list() {
      return serialize(storage, async () => {
        const owners = await read();
        return (await get()).filter(rule => owners[rule.id] === owner).map(clone);
      });
    },
    install(rules, { check } = {}) {
      if (!Array.isArray(rules) || rules.some(rule => !object(rule))) throw new PeerError('invalid', 'Invalid network rules');
      const ids = ruleIds(rules.map(rule => rule.id));
      return serialize(storage, async () => {
        const owners = await read();
        for (const ruleId of ids) if (owners[ruleId] && owners[ruleId] !== owner) throw new PeerError('denied', `Rule ${ruleId} belongs to another namespace`);
        const previous = (await get()).filter(rule => ids.includes(rule.id));
        if (session && previous.some(rule => owners[rule.id] !== owner)) throw new PeerError('denied', 'Rule ID is already in use');
        await check?.();
        if (session) {
          const reserved = { ...owners };
          for (const ruleId of ids) reserved[ruleId] = owner;
          await storage.set({ [key]: reserved });
          try { await update({ removeRuleIds: ids, addRules: clone(rules) }); }
          catch (error) { await storage.set({ [key]: owners }); throw error; }
          return ids;
        }
        await update({ removeRuleIds: ids, addRules: clone(rules) });
        for (const ruleId of ids) owners[ruleId] = owner;
        try { await storage.set({ [key]: owners }); }
        catch (error) { await update({ removeRuleIds: ids, addRules: previous }); throw error; }
        return ids;
      });
    },
    remove(ids, { check } = {}) {
      ruleIds(ids);
      return serialize(storage, async () => {
        const owners = await read();
        for (const ruleId of ids) if (owners[ruleId] !== owner) throw new PeerError('denied', `Rule ${ruleId} is not owned by this namespace`);
        return await removeOwned(owners, ids, check);
      });
    },
    clear() {
      return serialize(storage, async () => {
        const owners = await read();
        const ids = Object.keys(owners).filter(ruleId => owners[ruleId] === owner).map(Number);
        return await removeOwned(owners, ids);
      });
    },
  };
}
