import { PeerError } from './index.mjs';
import { createRuleRegistry } from './workspace.mjs';

const label = '[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?';
const hostnamePattern = new RegExp(`^(?:${label}\\.)*${label}$`);
const hostname = value => typeof value === 'string' && value.length <= 253 && hostnamePattern.test(value);
const hostnames = value => Array.isArray(value) && value.length > 0 && value.every(hostname);
const covers = (site, host) => host === site || host.endsWith(`.${site}`);
const same = (left, right) => left.length === right.length && left.every((value, index) => value === right[index]);

function host(value) {
  let url;
  try { url = new URL(value); } catch {}
  const name = url?.hostname.replace(/\.$/, '');
  if (!['http:', 'https:'].includes(url?.protocol) || !hostname(name)) throw new PeerError('unsupported', 'Blocking needs an HTTP(S) page with a hostname');
  return name;
}

/**
 * Blocks requests that pages of the enabled sites make to the listed third-party domains. One dynamic rule
 * holds the enabled sites, so the browser keeps them. A site covers its subdomains, schemes and ports.
 */
export function createSiteBlocker({ network, storage, namespace, domains }) {
  const listed = Array.isArray(domains) ? [...new Set(domains.map(value => String(value).toLowerCase()))].sort() : [];
  if (!hostnames(listed)) throw new PeerError('invalid', 'Blocking needs a list of ASCII hostnames');
  const registry = createRuleRegistry({ network, storage, namespace });
  let pending = Promise.resolve();

  async function read() {
    const rules = await registry.list();
    if (!rules.length) return { sites: [], domains: listed };
    const [{ id, action, condition }] = rules;
    if (rules.length !== 1 || action?.type !== 'block' || condition?.domainType !== 'thirdParty'
      || !hostnames(condition.initiatorDomains) || !hostnames(condition.requestDomains)) {
      throw new PeerError('unavailable', 'The namespace holds rules that are not site blocking');
    }
    return { id, sites: [...condition.initiatorDomains].sort(), domains: [...condition.requestDomains].sort() };
  }

  async function apply(url, enabled, check) {
    const name = host(url);
    const before = await read();
    const inherited = before.sites.some(site => site !== name && covers(site, name));
    if (!enabled && inherited) throw new PeerError('denied', 'Blocking is enabled on the parent hostname');
    const sites = before.sites.filter(site => site !== name);
    if (enabled && (!inherited || before.sites.includes(name))) sites.push(name);
    sites.sort();
    if (!sites.length) {
      if (before.id !== undefined) await registry.remove([before.id], { check });
    } else if (!same(sites, before.sites) || (enabled && !same(before.domains, listed))) {
      let { id } = before;
      if (id === undefined) {
        const used = new Set((await network.getDynamicRules()).map(rule => rule.id));
        do { id = (crypto.getRandomValues(new Uint32Array(1))[0] >>> 1) || 1; } while (used.has(id));
      }
      await registry.install([{
        id, action: { type: 'block' },
        condition: {
          initiatorDomains: sites, requestDomains: enabled ? listed : before.domains,
          domainType: 'thirdParty', excludedResourceTypes: ['main_frame'],
        },
      }], { check });
    }
    if ((await read()).sites.some(site => covers(site, name)) !== enabled) throw new PeerError('unavailable', 'The browser did not apply the rule');
    return enabled;
  }

  return {
    async enabled(url) {
      const name = host(url);
      await pending;
      return (await read()).sites.some(site => covers(site, name));
    },
    /** `check` may throw when the page the person chose has changed. It runs just before the rules change. */
    set(url, enabled, { check } = {}) {
      if (typeof enabled !== 'boolean') throw new PeerError('invalid', 'Enabled must be a boolean');
      const result = pending.then(() => apply(url, enabled, check));
      pending = result.catch(() => {});
      return result;
    },
  };
}
