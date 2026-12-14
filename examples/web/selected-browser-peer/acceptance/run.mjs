import assert from 'node:assert/strict';
import { once } from 'node:events';
import { cp, mkdir, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { chromeBrowser, firefoxBrowser, until } from './browser.mjs';
import { nativeFixture } from './native.mjs';

const packageDirectory = resolve(fileURLToPath(new URL('../../../../pkg/ext-web/', import.meta.url)));
const caller = 'native:fixture';
const operations = ['document.describe', 'script.run', 'network.install', 'network.remove'];
const defaultPrograms = {
  chrome: process.platform === 'darwin' ? '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome' : 'google-chrome',
  firefox: process.platform === 'darwin' ? '/Applications/Firefox.app/Contents/MacOS/firefox' : 'firefox',
};

async function extensionFiles({ addon, origin, name, firefoxId, video, hostName }) {
  const match = new URL(origin).hostname;
  await mkdir(addon);
  await cp(packageDirectory, join(addon, 'sdk'), {
    recursive: true,
    filter: path => path === packageDirectory || /\.mjs$/.test(path) && !/test\.mjs$/.test(path),
  });
  const manifest = {
    manifest_version: 3, name: 'Ext selected-document fixture', version: '1.0',
    permissions: ['tabs', 'scripting', 'webNavigation', 'declarativeNetRequest', 'storage', ...(hostName ? ['nativeMessaging'] : [])],
    host_permissions: [`http://${match}/*`],
    web_accessible_resources: [{ resources: ['receiver.mjs', 'sdk/*.mjs'], matches: [`http://${match}/*`] }],
    ...(name === 'firefox'
      ? { background: { scripts: ['background.mjs'], type: 'module' }, browser_specific_settings: { gecko: { id: firefoxId } } }
      : { background: { service_worker: 'background.mjs', type: 'module' } }),
  };
  const methods = [...operations, ...(video?.operations ?? [])];
  await Promise.all([
    writeFile(join(addon, 'manifest.json'), JSON.stringify(manifest)),
    writeFile(join(addon, 'receiver.js'), 'import((globalThis.browser ?? globalThis.chrome).runtime.getURL("receiver.mjs")).then(() => null);\n'),
    writeFile(join(addon, 'receiver.mjs'), `
      import { createSelectedDocument } from './sdk/selected.mjs';
      ${video ? "import { createSelectedVideoOperations } from './sdk/video.mjs';" : ''}
      createSelectedDocument({
        runtime: (globalThis.browser ?? globalThis.chrome).runtime, document,
        scripts: { mark(input) { document.documentElement.dataset.selectedMarker = input; return { marked: true }; } },
        ${video ? 'createOperations: () => createSelectedVideoOperations({ document, navigator }),' : ''}
      });
    `),
    writeFile(join(addon, 'control.html'), '<!doctype html><meta charset=utf-8><script type=module src="control.mjs"></script>'),
    writeFile(join(addon, 'control.mjs'), `
      globalThis.fixture = value => (globalThis.browser ?? globalThis.chrome).runtime.sendMessage(value);
    `),
    writeFile(join(addon, 'background.mjs'), `
      import { createSelectedTabPeer } from './sdk/selected.mjs';
      import { connectSelectedNativePeer } from './sdk/selected-native.mjs';
      const browser = globalThis.browser ?? globalThis.chrome;
      const caller = ${JSON.stringify(caller)};
      const origin = ${JSON.stringify(origin)};
      const methods = ${JSON.stringify(methods)};
      const peer = createSelectedTabPeer({
        browser, receiverFile: 'receiver.js', networkNamespace: 'fixture',
        networkRules: { 'block-test': { id: 40001, pathname: '/blocked', resourceTypes: ['xmlhttprequest'] } },
        authorize: id => id === caller, onError: error => console.error(error),
      });
      let native;
      async function run(request) {
        if (request.action === 'native-connect') {
          native = connectSelectedNativePeer({ runtime: browser.runtime,
            hostName: ${JSON.stringify(hostName ?? '')}, caller, methods: ['capabilities', ...methods], peer });
          return true;
        }
        if (request.action === 'native-close') { native?.close(); return true; }
        if (request.action === 'select') {
          const tabs = await browser.tabs.query({});
          const tab = tabs.find(tab => tab.url === origin + request.path);
          if (!tab) throw Object.assign(new Error('Fixture tab is unavailable'), { code: 'fixture' });
          return await peer.select({
            tabId: tab.id, origin: request.selectionOrigin ?? origin, caller, methods, scripts: ['mark'], rules: ['block-test'],
          });
        }
        if (request.action === 'revoke') { await peer.revoke(request.input.handle); return true; }
        return await peer.call(request.operation, request.input, { caller: request.caller ?? caller });
      }
      browser.runtime.onMessage.addListener((request, sender, reply) => {
        if (sender.id !== browser.runtime.id || sender.url !== browser.runtime.getURL('control.html')) return;
        run(request).then(value => reply({ value }), error => reply({ error: { code: error.code, message: error.message, cause: error.cause?.message } }));
        return true;
      });
    `),
  ]);
}

async function runChecks({ browser, origin, video, native }) {
  const target = await browser.open(origin + '/target');
  const control = await browser.open(origin + '/control');
  const ui = await browser.open(browser.manifestOrigin + 'control.html');
  const fixture = value => ui.evaluate(`fixture(${JSON.stringify(value)})`);
  await until(() => ui.evaluate('Boolean(globalThis.fixture)'), 'extension control page');
  if (native) await native.connect({ fixture, browser });
  const local = (operation, input, caller) => fixture({ action: 'call', operation, input, caller });
  const call = native ? native.call : local;
  const select = async path => {
    const result = await until(async () => {
      const response = await fixture({ action: 'select', path });
      return response.error?.code === 'fixture' ? false : response;
    }, `tab at ${path}`);
    assert.ok(result.value?.handle, JSON.stringify(result));
    return result.value;
  };
  const { handle, methods } = await select('/target');
  for (const method of operations) assert.ok(methods.includes(method), `missing ${method}; offered ${methods}`);
  assert.equal((await local('document.describe', { handle }, 'wrong:caller')).error?.code, 'denied');
  assert.deepEqual((await call('document.describe', { handle })).value, { origin, title: 'target' });
  assert.deepEqual((await call('script.run', { handle, script: 'mark', input: 'reviewed' })).value, { marked: true });
  assert.equal(await target.evaluate('document.documentElement.dataset.selectedMarker'), 'reviewed');
  assert.equal(await control.evaluate('document.documentElement.dataset.selectedMarker'), undefined);

  const requestBlocked = tab => tab.evaluate('fetch("/blocked", { cache: "no-store" }).then(() => false, () => true)');
  assert.equal(await requestBlocked(target), false);
  assert.deepEqual((await call('network.install', { handle, rule: 'block-test' })).value, { rule: 'block-test', installed: true });
  assert.equal(await requestBlocked(target), true);
  assert.equal(await requestBlocked(control), false);
  assert.deepEqual((await call('network.remove', { handle, rule: 'block-test' })).value, { rule: 'block-test', installed: false });
  assert.equal(await requestBlocked(target), false);

  const videoHandle = await video?.check({ target, control, handle, methods, call });
  assert.deepEqual((await call('network.install', { handle, rule: 'block-test' })).value, { rule: 'block-test', installed: true });
  await target.navigate(origin + '/replacement');
  await until(async () => (await call('document.describe', { handle })).error?.code === 'stale', 'navigation revocation');
  if (videoHandle) assert.equal((await call('video.observe', videoHandle)).error?.code, 'stale');
  await until(() => target.evaluate('location.pathname === "/replacement"'), 'replacement page');
  await until(async () => !await requestBlocked(target), 'network rule removal after navigation');
  assert.equal((await fixture({ action: 'revoke', input: { handle } })).value, true);
  const denied = await fixture({ action: 'select', path: '/replacement', selectionOrigin: origin.replace('127.0.0.1', 'localhost') });
  assert.deepEqual(denied.error, { code: 'denied', message: 'Selected origin permission is missing' });
  const second = await select('/replacement');
  if (native) {
    assert.equal((await fixture({ action: 'native-close' })).value, true);
    await until(async () => (await local('document.describe', { handle: second.handle })).error?.code === 'stale', 'native disconnect revocation');
  } else {
    assert.equal((await fixture({ action: 'revoke', input: { handle: second.handle } })).value, true);
    assert.equal((await call('document.describe', { handle: second.handle })).error?.code, 'stale');
  }
}

export async function runSuite({ video, native = process.argv.includes('--native') ? nativeFixture() : undefined } = {}) {
  const name = process.argv[2];
  const headed = process.argv.includes('--headed');
  if (!Object.hasOwn(defaultPrograms, name)) throw new Error('Usage: node run.mjs chrome|firefox [--headed] [--native]');
  const base = await mkdtemp(join(tmpdir(), 'ext-selected-browser-'));
  const profile = join(base, 'profile');
  const addon = join(base, 'addon');
  let media = null;
  const server = createServer((request, response) => {
    if (request.url?.startsWith('/blocked')) {
      response.writeHead(200, { 'Cache-Control': 'no-store' }).end('example response');
      return;
    }
    if (request.url === '/media.webm') {
      response.writeHead(200, { 'Content-Type': 'video/webm' }).end(media);
      return;
    }
    const page = ['/target', '/control', '/replacement'].find(path => path === request.url);
    if (!page) { response.writeHead(404).end(); return; }
    response.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
    response.end(`<!doctype html><meta charset=utf-8><title>${page.slice(1)}</title><h1>${page.slice(1)}</h1>${video?.html ?? ''}`);
  });
  let browser;
  try {
    if (video) media = await readFile(await video.prepare(base));
    server.listen(0, '127.0.0.1');
    await once(server, 'listening');
    const origin = `http://127.0.0.1:${server.address().port}`;
    const program = process.env.EXT_BROWSER ?? defaultPrograms[name];
    const firefoxId = 'selected-document-fixture@example.invalid';
    await mkdir(profile);
    const hostName = native?.hostName;
    await extensionFiles({ addon, origin, name, firefoxId, video, hostName });
    if (native) await native.setup({ name, base, addon, profile, firefoxId });
    const launch = name === 'chrome' ? chromeBrowser : firefoxBrowser;
    browser = await launch({ program, profile, addon, env: process.env, headed, firefoxId });
    await runChecks({ browser, origin, video, native });
    console.log(`${browser.version}: selected document, packaged script, isolated rule, navigation and revocation passed${video ? ' with video' : ''}${native ? ' over Native Messaging' : ''}`);
  } finally {
    try { await browser?.close(); }
    finally {
      server.close();
      await native?.close();
      await rm(base, { recursive: true, force: true });
    }
  }
}

if (resolve(process.argv[1]) === fileURLToPath(import.meta.url)) await runSuite();
