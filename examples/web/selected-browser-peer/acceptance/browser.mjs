import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { setTimeout as delay } from 'node:timers/promises';

const timeout = 15_000;

export async function until(action, label) {
  const end = Date.now() + timeout;
  let failure;
  while (Date.now() < end) {
    try {
      const result = await action();
      if (result) return result;
    } catch (error) {
      failure = error;
    }
    await delay(60);
  }
  throw new Error(`Timed out waiting for ${label}`, { cause: failure });
}

function driver(program, args, options) {
  const proc = spawn(program, args, options);
  const exited = new Promise(resolve => {
    proc.once('exit', resolve);
    proc.once('error', resolve);
  });
  let stderr = '';
  proc.stderr.setEncoding('utf8').on('data', text => { stderr = (stderr + text).slice(-6000); });
  const pending = new Map();
  let sequence = 0;
  let send;
  proc.once('error', error => rejectPending(error));
  proc.once('exit', code => rejectPending(new Error(`Browser stopped (${code})\n${stderr}`)));

  function rejectPending(error) {
    for (const { reject } of pending.values()) reject(error);
    pending.clear();
  }
  async function call(method, params = {}, sessionId) {
    const id = ++sequence;
    let timer;
    try {
      return await new Promise((resolve, reject) => {
        timer = setTimeout(() => reject(new Error(`${method} timed out\n${stderr}`)), timeout);
        pending.set(id, { method, resolve, reject });
        send(JSON.stringify({ id, method, params, sessionId }));
      });
    } finally {
      clearTimeout(timer);
      pending.delete(id);
    }
  }
  function receive(text) {
    const message = JSON.parse(text);
    const entry = pending.get(message.id);
    if (!entry) return;
    if (message.error) entry.reject(new Error(`${entry.method}: ${message.error.message ?? message.message}`));
    else entry.resolve(message.result);
  }
  return {
    proc, call, receive, connect: value => { send = value; }, log: () => stderr,
    async close() {
      proc.kill('SIGTERM');
      const stopped = await Promise.race([exited.then(() => true), delay(3000, false, { ref: false })]);
      if (!stopped) {
        proc.kill('SIGKILL');
        await exited;
      }
    },
  };
}

function evaluateExpression(expression) {
  return `(async () => JSON.stringify(await (${expression})))()`;
}

export async function chromeBrowser({ program, profile, addon, env, headed }) {
  const args = ['--remote-debugging-pipe', '--enable-unsafe-extension-debugging', `--user-data-dir=${profile}`,
    '--disable-background-networking', '--no-first-run', '--no-default-browser-check', 'about:blank'];
  if (!headed) args.unshift('--headless=new');
  const browser = driver(program, args, { env, stdio: ['ignore', 'ignore', 'pipe', 'pipe', 'pipe'] });
  const { proc, call } = browser;
  let buffer = '';
  proc.stdio[4].setEncoding('utf8').on('data', text => {
    buffer += text;
    const frames = buffer.split('\0');
    buffer = frames.pop();
    for (const frame of frames) browser.receive(frame);
  });
  proc.stdio[3].on('error', () => {});
  browser.connect(text => proc.stdio[3].write(`${text}\0`));

  try {
    const { id } = await call('Extensions.loadUnpacked', { path: addon });
    const { product: version } = await call('Browser.getVersion');
    return {
      addonId: id,
      version,
      manifestOrigin: `chrome-extension://${id}/`,
      close: () => browser.close(),
      async open(url) {
        const { targetId } = await call('Target.createTarget', { url: 'about:blank' });
        const { sessionId } = await call('Target.attachToTarget', { targetId, flatten: true });
        const page = (method, params) => call(method, params, sessionId);
        const tab = {
          navigate: url => page('Page.navigate', { url }),
          activate: () => call('Target.activateTarget', { targetId }),
          async evaluate(expression) {
            const result = await page('Runtime.evaluate', {
              expression: evaluateExpression(expression), returnByValue: true, awaitPromise: true,
            });
            if (result.exceptionDetails) {
              throw new Error(result.exceptionDetails.exception?.description ?? result.exceptionDetails.text);
            }
            return result.result.value === undefined ? undefined : JSON.parse(result.result.value);
          },
          async click(x, y) {
            await page('Input.dispatchMouseEvent', { type: 'mousePressed', x, y, button: 'left', clickCount: 1 });
            await page('Input.dispatchMouseEvent', { type: 'mouseReleased', x, y, button: 'left', clickCount: 1 });
          },
        };
        await tab.navigate(url);
        return tab;
      },
    };
  } catch (error) {
    await browser.close();
    throw error;
  }
}

export async function firefoxBrowser({ program, profile, addon, env, headed, firefoxId }) {
  const args = ['--no-remote', '-profile', profile, '--remote-debugging-port', '0', 'about:blank'];
  if (!headed) args.unshift('--headless');
  const browser = driver(program, args, { env: { ...env, MOZ_REMOTE_ALLOW_SYSTEM_ACCESS: '1' }, stdio: ['ignore', 'ignore', 'pipe'] });
  let socket;
  try {
    const match = await until(() => browser.log().match(/WebDriver BiDi listening on (ws:\/\/127\.0\.0\.1:\d+)/), 'Firefox BiDi');
    socket = new WebSocket(`${match[1]}/session`);
    await Promise.race([once(socket, 'open'), once(socket, 'error').then(() => { throw new Error('Firefox BiDi connection failed'); }),
      delay(timeout, null, { ref: false }).then(() => { throw new Error('Firefox BiDi connection timed out'); })]);
    socket.addEventListener('message', event => browser.receive(event.data));
    browser.connect(text => socket.send(text));
    const { call } = browser;
    const session = await call('session.new', { capabilities: { alwaysMatch: { browserName: 'firefox' } } });
    const { extension } = await call('webExtension.install', { extensionData: { type: 'path', path: addon } });
    if (extension !== firefoxId) throw new Error(`Unexpected Firefox extension ID ${extension}`);
    const installed = (await call('webExtension.moz:listExtensions')).extensions;
    const manifestOrigin = installed.find(item => item.id === firefoxId)?.policy?.extensionURL;
    if (!manifestOrigin) throw new Error('Missing temporary Firefox extension URL');
    return {
      addonId: extension,
      version: `Firefox/${session.capabilities.browserVersion}`,
      manifestOrigin,
      async close() { socket.close(); await browser.close(); },
      async open(url) {
        const { context } = await call('browsingContext.create', { type: 'tab' });
        const tab = {
          navigate: url => call('browsingContext.navigate', { context, url, wait: 'complete' }),
          activate: () => call('browsingContext.activate', { context }),
          async evaluate(expression) {
            const result = await call('script.evaluate', {
              expression: evaluateExpression(expression), target: { context }, awaitPromise: true,
            });
            if (result.type === 'exception') throw new Error(result.exceptionDetails.text);
            return result.result.value === undefined ? undefined : JSON.parse(result.result.value);
          },
          click: (x, y) => call('input.performActions', {
            context, actions: [{ type: 'pointer', id: 'mouse', parameters: { pointerType: 'mouse' }, actions: [
              { type: 'pointerMove', x: Math.round(x), y: Math.round(y), origin: 'viewport' },
              { type: 'pointerDown', button: 0 }, { type: 'pointerUp', button: 0 },
            ] }],
          }),
        };
        await tab.navigate(url);
        return tab;
      },
    };
  } catch (error) {
    socket?.close();
    await browser.close();
    throw error;
  }
}
