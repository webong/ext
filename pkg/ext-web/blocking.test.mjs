import assert from 'node:assert/strict';
import { test } from 'node:test';
import { createSiteBlocker } from './blocking.mjs';

function setup(existing = []) {
  const rules = new Map(existing.map(rule => [rule.id, rule])), saved = {};
  const updates = [];
  const options = {
    namespace: 'blocking', domains: ['tracker.example', 'Ads.Example'],
    storage: {
      get: async keys => Object.fromEntries([keys].flat().map(key => [key, structuredClone(saved[key])])),
      set: async values => { Object.assign(saved, structuredClone(values)); },
    },
    network: {
      getDynamicRules: async () => [...rules.values()],
      updateDynamicRules: async change => {
        updates.push(change);
        for (const id of change.removeRuleIds) rules.delete(id);
        for (const rule of change.addRules ?? []) rules.set(rule.id, rule);
      },
    },
  };
  return { blocker: createSiteBlocker(options), rules, updates, options };
}
const page = 'https://news.example/story';

test('one rule blocks listed third parties for enabled sites', async () => {
  const other = { id: 9, action: { type: 'allow' }, condition: {} };
  const { blocker, rules } = setup([other]);
  assert.equal(await blocker.enabled(page), false);
  assert.deepEqual(await Promise.all([blocker.set(page, true), blocker.set('http://b.example:8080/', true)]), [true, true]);
  const [, rule] = rules.values();
  assert.equal(rules.size, 2);
  assert.deepEqual(rule, { id: rule.id, action: { type: 'block' }, condition: {
    initiatorDomains: ['b.example', 'news.example'], requestDomains: ['ads.example', 'tracker.example'],
    domainType: 'thirdParty', excludedResourceTypes: ['main_frame'],
  } });
  assert.equal(await blocker.enabled('http://www.news.example:81/'), true, 'a site covers its subdomains');
  assert.equal(await blocker.enabled('https://notnews.example/'), false);
  await blocker.set(page, false);
  assert.equal(await blocker.enabled('https://b.example/'), true);
  await blocker.set('https://b.example/', false);
  assert.deepEqual([...rules.values()], [other]);
});

test('a parent site decides for its subdomains', async () => {
  const { blocker, updates } = setup();
  await blocker.set(page, true);
  await blocker.set('https://www.news.example/', true);
  assert.equal(updates.length, 1, 'already covered');
  await assert.rejects(blocker.set('https://www.news.example/', false), { code: 'denied' });
});

test('a changed page, a wrong URL or a foreign rule changes nothing', async () => {
  const { blocker, updates, options } = setup();
  await assert.rejects(blocker.set(page, true, { check() { throw new Error('moved'); } }), /moved/);
  await assert.rejects(blocker.set('about:blank', true), { code: 'unsupported' });
  await assert.rejects(blocker.enabled('file:///a'), { code: 'unsupported' });
  assert.deepEqual(updates, []);
  await blocker.set(page, true);
  await assert.rejects(blocker.set(page, false, { check() { throw new Error('moved'); } }), /moved/);
  assert.equal(await blocker.enabled(page), true);
  for (const domains of [[], ['not a host'], ['https://a.example'], undefined]) {
    assert.throws(() => createSiteBlocker({ ...options, domains }), { code: 'invalid' });
  }
});

test('a new list of domains applies when a site is next enabled', async () => {
  const { blocker, options, rules } = setup();
  await blocker.set(page, true);
  const next = createSiteBlocker({ ...options, domains: ['new.example'] });
  assert.equal(await next.enabled(page), true);
  await next.set(page, true);
  assert.deepEqual([...rules.values()][0].condition.requestDomains, ['new.example']);
});
