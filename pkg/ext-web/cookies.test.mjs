import assert from 'node:assert/strict';
import { test } from 'node:test';
import { createCookieReader } from './cookies.mjs';

const selection = { storeId: 'store-2', tabId: 7, sites: ['https://example.com/account?a=1#b'], names: ['session'] };
const cookie = {
  name: 'session', value: 'secret', domain: 'example.com', path: '/account', storeId: 'store-2', sameSite: 'lax',
  secure: true, httpOnly: true, hostOnly: true, session: true, firstPartyDomain: '',
};
const refuses = (code, run) => assert.rejects(async () => run(), error => error.code === code);

function setup({ rows = [cookie], allowed = true, tabIds = [7], ...options } = {}) {
  const asked = [], queries = [];
  const reader = createCookieReader({
    cookies: {
      getAllCookieStores: async () => [{ id: 'store-2', tabIds }],
      getAll: async details => { queries.push(details); return rows; },
    },
    permissions: { request: async details => { asked.push(details); return allowed; }, contains: async () => allowed },
    ...options,
  });
  return { reader, asked, queries };
}

test('a read asks inside the gesture and queries only the selection', async () => {
  const { reader, asked, queries } = setup();
  const checks = [];
  const pending = reader.read(selection, { check: () => { checks.push(queries.length); } });
  assert.deepEqual(asked, [{ permissions: ['cookies'], origins: ['https://example.com/*'] }], 'asked before any await');
  assert.deepEqual(await pending, [cookie]);
  assert.deepEqual(queries, [{ url: 'https://example.com/account', name: 'session', storeId: 'store-2' }]);
  assert.deepEqual(checks, [0, 1], 'checked before and after');
  assert.deepEqual(reader.describe(selection).permissions, asked[0]);
});

test('nothing is read without permission, the store or an unchanged selection', async () => {
  const denied = setup({ allowed: false });
  await refuses('denied', () => denied.reader.read(selection));
  const moved = setup({ tabIds: [8] });
  await refuses('stale', () => moved.reader.read(selection));
  const changed = setup();
  await assert.rejects(changed.reader.read(selection, { check() { throw new Error('changed'); } }), /changed/);
  assert.deepEqual([...denied.queries, ...moved.queries, ...changed.queries], []);
});

test('a cookie outside the selection refuses the whole read', async () => {
  for (const [change, code] of [
    [{ storeId: 'other' }, 'unavailable'], [{ name: 'other' }, 'unavailable'], [{ secure: undefined }, 'unavailable'],
    [{ session: false }, 'unavailable'], [{ domain: 'ample.com' }, 'denied'], [{ path: '/acc' }, 'denied'],
    [{ firstPartyDomain: 'news.example' }, 'denied'], [{ partitionKey: { topLevelSite: 'https://news.example' } }, 'denied'],
  ]) {
    await refuses(code, () => setup({ rows: [{ ...cookie, ...change }] }).reader.read(selection));
  }
  await refuses('denied', () => setup().reader.read({ ...selection, sites: ['http://example.com/account'] })); // a secure cookie
  const wide = { ...cookie, domain: '.example.com', hostOnly: false, path: '/' };
  assert.deepEqual(await setup({ rows: [wide] }).reader.read({ ...selection, sites: ['https://a.example.com/'] }), [wide]);
});

test('partitions and first-party domains need a browser that filters by them', async () => {
  const scoped = { ...selection, partition: { topLevelSite: 'https://news.example' }, firstPartyDomain: 'news.example' };
  const row = { ...cookie, firstPartyDomain: 'news.example', partitionKey: { topLevelSite: 'https://news.example' } };
  const { reader, queries } = setup({ rows: [row], partitions: true, firstPartyDomains: true });
  assert.deepEqual(await reader.read(scoped), [row]);
  assert.deepEqual(queries[0].partitionKey, { topLevelSite: 'https://news.example' });
  assert.equal(queries[0].firstPartyDomain, 'news.example');
  const plain = setup();
  await refuses('unsupported', () => plain.reader.read(scoped));
  await refuses('unsupported', () => plain.reader.read({ ...selection, firstPartyDomain: 'news.example' }));
  assert.deepEqual(plain.asked, []);
});

test('invalid selections ask for nothing', async () => {
  const { reader, asked } = setup();
  for (const change of [{ sites: [] }, { names: [] }, { names: ['a\n'] }, { storeId: '' }, { tabId: -1 },
    { sites: ['file:///etc/passwd'] }, { sites: ['https://user:pass@example.com'] }]) {
    await refuses('invalid', () => reader.read({ ...selection, ...change }));
  }
  assert.deepEqual(asked, []);
  assert.throws(() => createCookieReader({ cookies: undefined, permissions: undefined }), { code: 'unavailable' });
});
