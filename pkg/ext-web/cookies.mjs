import { PeerError } from './index.mjs';

const MAX_BYTES = 8 * 1024 * 1024;
const control = /[\x00-\x1f\x7f]/;
const invalid = message => new PeerError('invalid', message);
const text = (value, max) => typeof value === 'string' && value.length > 0 && value.length <= max && !control.test(value);

function site(value) {
  let url;
  try { url = new URL(value); } catch { throw invalid('Cookie site must be a URL'); }
  if (value.length > 2048 || !['http:', 'https:'].includes(url.protocol) || url.username || url.password || !url.hostname) {
    throw invalid('Cookie site must be an HTTP(S) URL without credentials');
  }
  url.hash = '';
  url.search = '';
  return url.href;
}

function list(values, max, convert) {
  if (!Array.isArray(values) || !values.length || values.length > max) throw invalid(`Select 1 to ${max} sites or names`);
  return Object.freeze([...new Set(values.map(convert))].sort());
}

/**
 * Reads named cookies of named sites from one cookie store, through the extension's own cookies API.
 * It never logs, stores or sends a value. Pages and content scripts don't have the API.
 */
export function createCookieReader({
  cookies = globalThis.browser?.cookies ?? globalThis.chrome?.cookies,
  permissions = globalThis.browser?.permissions ?? globalThis.chrome?.permissions,
  // A browser that ignores a filter would return cookies of every partition, so the caller says which it honours.
  partitions = false, firstPartyDomains = false,
} = {}) {
  if (!cookies?.getAll || !cookies?.getAllCookieStores || !permissions?.request || !permissions?.contains) {
    throw new PeerError('unavailable', 'Cookies and permissions APIs unavailable');
  }

  /** The checked selection and the permissions it needs, to show before the person agrees to it. */
  function describe(input) {
    if (!text(input?.storeId, 256)) throw invalid('Invalid cookie store');
    if (input.tabId !== undefined && (!Number.isSafeInteger(input.tabId) || input.tabId < 0)) throw invalid('Invalid tab ID');
    const sites = list(input.sites, 16, site);
    const names = list(input.names, 32, name => {
      if (!text(name, 256)) throw invalid('Invalid cookie name');
      return name;
    });
    let partition;
    if (input.partition !== undefined) {
      const top = site(input.partition?.topLevelSite);
      if (top !== `${new URL(top).origin}/`) throw invalid('A cookie partition is a top-level site origin');
      if (!partitions) throw new PeerError('unsupported', 'Partitioned cookie queries are not confirmed for this browser');
      partition = Object.freeze({ topLevelSite: new URL(top).origin });
    }
    const domain = input.firstPartyDomain;
    if (domain !== undefined) {
      if (!text(domain, 256) || /[ /]/.test(domain)) throw invalid('Invalid first-party domain');
      if (!firstPartyDomains) throw new PeerError('unsupported', 'First-party domain queries are not confirmed for this browser');
    }
    return Object.freeze({
      storeId: input.storeId, sites, names,
      ...(input.tabId === undefined ? {} : { tabId: input.tabId }),
      ...(partition && { partition }),
      ...(domain === undefined ? {} : { firstPartyDomain: domain }),
      permissions: Object.freeze({
        permissions: ['cookies'],
        origins: [...new Set(sites.map(value => `${new URL(value).protocol}//${new URL(value).hostname}/*`))],
      }),
    });
  }

  async function collect(selection, asked, check) {
    if (!await asked || !await permissions.contains(selection.permissions)) throw new PeerError('denied', 'Cookie or site permission denied');
    await check?.();
    const store = (await cookies.getAllCookieStores()).find(item => item.id === selection.storeId);
    if (!store || (selection.tabId !== undefined && !store.tabIds?.includes(selection.tabId))) {
      throw new PeerError('stale', 'The tab no longer uses the selected cookie store');
    }
    const found = new Map();
    for (const url of selection.sites) {
      for (const name of selection.names) {
        const rows = await cookies.getAll({
          url, name, storeId: selection.storeId,
          ...(selection.partition && { partitionKey: { ...selection.partition } }),
          ...(selection.firstPartyDomain === undefined ? {} : { firstPartyDomain: selection.firstPartyDomain }),
        });
        if (!Array.isArray(rows)) throw new PeerError('unavailable', 'The browser returned no cookie list');
        for (const row of rows) {
          requireInScope(row, selection, url, name);
          const key = JSON.stringify([row.firstPartyDomain ?? '', row.partitionKey ?? null, row.name, row.domain, row.path]);
          const previous = found.get(key);
          if (previous && JSON.stringify(previous) !== JSON.stringify(row)) throw new PeerError('stale', 'A cookie changed while it was read');
          found.set(key, structuredClone(row));
        }
      }
    }
    await check?.();
    const result = [...found.values()];
    if (new TextEncoder().encode(JSON.stringify(result)).length > MAX_BYTES) throw new PeerError('too_large', 'Cookies exceed 8 MiB');
    return result;
  }

  return {
    describe,
    /**
     * Call it in the click that agreed to the selection: the permission prompt needs that gesture.
     * `check` may throw when what the person selected has changed. It runs before and after the read.
     */
    read(input, { check } = {}) {
      const selection = describe(input);
      const asked = permissions.request(selection.permissions); // before any await, to keep the gesture
      return collect(selection, asked, check);
    },
  };
}

function requireInScope(row, selection, site, name) {
  const partition = row?.partitionKey;
  if (!row || row.name !== name || row.storeId !== selection.storeId
    || ['value', 'domain', 'path', 'sameSite'].some(key => typeof row[key] !== 'string')
    || ['secure', 'httpOnly', 'hostOnly', 'session'].some(key => typeof row[key] !== 'boolean')
    || (row.session ? row.expirationDate !== undefined : !(row.expirationDate >= 0))) {
    throw new PeerError('unavailable', 'The browser returned an incomplete cookie or one of another store');
  }
  const url = new URL(site);
  const domain = row.domain.replace(/^\./, '').toLowerCase();
  const onHost = url.hostname === domain || (!row.hostOnly && url.hostname.endsWith(`.${domain}`));
  const onPath = url.pathname === row.path || url.pathname.startsWith(row.path.endsWith('/') ? row.path : `${row.path}/`);
  if (!domain || !onHost || !row.path.startsWith('/') || !onPath || (row.secure && url.protocol !== 'https:')
    || (row.firstPartyDomain || '') !== (selection.firstPartyDomain ?? '')
    || (partition?.topLevelSite || '') !== (selection.partition?.topLevelSite ?? '')) {
    throw new PeerError('denied', 'The browser returned a cookie outside the selection');
  }
}
