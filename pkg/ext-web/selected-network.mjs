import { PeerError } from './index.mjs';
import { createRuleRegistry } from './workspace.mjs';
import { object, validName } from './selected-contract.mjs';

const resourceTypes = new Set(['stylesheet', 'script', 'image', 'font', 'media', 'xmlhttprequest', 'ping', 'other']);
const escapeRegex = value => [...value].map(character =>
  '\\.^$|?*+()[]{}'.includes(character) ? '\\' + character : character).join('');

export function createSelectedNetwork(browser, namespace, rules = {}) {
  if (!object(rules) || Object.keys(rules).length > 32) throw new PeerError('invalid', 'Invalid approved network rules');
  const approved = new Map();
  const ids = new Set();
  for (const [key, rule] of Object.entries(rules)) {
    if (!validName(key) || !rule || !Number.isInteger(rule.id) || rule.id < 1 || rule.id > 0x7fffffff || ids.has(rule.id)
      || typeof rule.pathname !== 'string' || !/^\/(?!\/)[A-Za-z0-9._~!$&'()+,;=:@%/-]{1,240}$/.test(rule.pathname)
      || new URL(rule.pathname, 'https://example.test').pathname !== rule.pathname
      || !Array.isArray(rule.resourceTypes) || !rule.resourceTypes.length
      || !rule.resourceTypes.every(type => resourceTypes.has(type))) throw new PeerError('invalid', 'Invalid approved network rule');
    ids.add(rule.id);
    approved.set(key, { id: rule.id, pathname: rule.pathname, resourceTypes: [...new Set(rule.resourceTypes)] });
  }
  if (!approved.size) return null;
  if (!namespace) throw new PeerError('invalid', 'Network rules require a dedicated namespace');
  const network = browser.declarativeNetRequest;
  const storage = browser.storage?.local;
  if (!network?.getSessionRules || !network.updateSessionRules || !network.isRegexSupported || !storage
    || !browser.webNavigation.onBeforeNavigate) return null;
  const registry = createRuleRegistry({ network, storage, namespace, scope: 'session' });
  const owned = new Map();
  let queue = Promise.resolve();
  const serialize = operation => {
    const result = queue.then(operation);
    queue = result.catch(() => {});
    return result;
  };
  let recovery;
  const recover = () => recovery ??= serialize(() => registry.clear()).catch(error => {
    recovery = undefined;
    throw error;
  });
  const hasPermission = async () => {
    for (const permission of ['declarativeNetRequest', 'declarativeNetRequestWithHostAccess']) {
      try { if (await browser.permissions.contains({ permissions: [permission] })) return true; }
      catch { /* This browser does not recognize the permission. */ }
    }
    return false;
  };
  return {
    recover,
    async available(keys) {
      return keys.some(key => approved.has(key)) && await hasPermission();
    },
    async apply(grant, operation, key, recheck) {
      if (!grant.rules.has(key) || !approved.has(key)) throw new PeerError('denied', 'Network rule was not granted');
      const rule = approved.get(key);
      return await serialize(async () => {
        if (!await hasPermission()) throw new PeerError('denied', 'Network rule permission is no longer granted');
        const current = owned.get(rule.id);
        if (operation === 'network.remove') {
          await recheck();
          if (current === grant) {
            await registry.remove([rule.id]);
            owned.delete(rule.id);
          }
          return { rule: key, installed: false };
        }
        if (current && current !== grant) throw new PeerError('denied', 'Network rule is in use by another selection');
        const regex = `^${escapeRegex(grant.origin + rule.pathname)}([?]|$)`;
        const { isSupported } = await network.isRegexSupported({ regex, isCaseSensitive: true });
        if (!isSupported) throw new PeerError('unsupported', 'Browser does not support the selected origin rule');
        await recheck();
        await registry.install([{
          id: rule.id,
          action: { type: 'block' },
          condition: { tabIds: [grant.tabId], regexFilter: regex, isUrlFilterCaseSensitive: true, resourceTypes: rule.resourceTypes },
        }]);
        owned.set(rule.id, grant);
        return { rule: key, installed: true };
      });
    },
    release(grant) {
      return serialize(async () => {
        const ids = [...owned].filter(([, owner]) => owner === grant).map(([id]) => id);
        if (ids.length) await registry.remove(ids);
        for (const id of ids) owned.delete(id);
      });
    },
  };
}
