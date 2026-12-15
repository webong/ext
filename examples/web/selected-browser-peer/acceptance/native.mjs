import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { createHash, generateKeyPairSync, randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { mkdir, readFile, rm, writeFile } from 'node:fs/promises';
import { isAbsolute, join } from 'node:path';
import { until } from './browser.mjs';

const shellQuote = value => "'" + value.replaceAll("'", "'\\''") + "'";
const requiredPath = name => {
  const value = process.env[name];
  if (!value || !isAbsolute(value)) throw new Error(`Set ${name} to an absolute path`);
  return value;
};

export function nativeFixture() {
  const executable = requiredPath('EXT_SELECTED_PEER_BIN');
  const pluginLibrary = requiredPath('EXT_PLEDGE_LIBRARY');
  const ledgerLibrary = requiredPath('EXT_LEDGER_LIBRARY');
  const hostName = 'org.ext.selected_fixture_' + randomBytes(6).toString('hex');
  let installedManifest;
  let allowed;
  let denied;
  let ledgerPath;

  function args(credential) {
    return ['--ledger-library', ledgerLibrary, '--ledger', ledgerPath, '--credential-file', credential];
  }

  async function invoke(operation, input, credential) {
    const child = spawn(executable, ['call', ...args(credential), '--operation', operation], {
      env: { ...process.env, EXT_PLEDGE_LIBRARY: pluginLibrary }, stdio: ['pipe', 'pipe', 'pipe'],
    });
    child.stdin.on('error', () => {});
    let out = '';
    let err = '';
    child.stdout.setEncoding('utf8').on('data', value => { out += value; });
    child.stderr.setEncoding('utf8').on('data', value => { err += value; });
    child.stdin.end(JSON.stringify(input) + '\n');
    const [status] = await once(child, 'close');
    if (status === 0) return { value: JSON.parse(out) };
    return { error: { code: err.match(/plugin: ([a-z_]+):/)?.[1], message: err.trim() } };
  }

  return {
    hostName,
    async setup({ name, base, addon, profile, firefoxId }) {
      let allowlist;
      let manifestDirectory;
      if (name === 'chrome') {
        manifestDirectory = join(profile, 'NativeMessagingHosts');
        await mkdir(manifestDirectory);
        const { publicKey } = generateKeyPairSync('rsa', { modulusLength: 2048 });
        const key = publicKey.export({ type: 'spki', format: 'der' });
        const id = createHash('sha256').update(key).digest('hex').slice(0, 32)
          .replace(/[0-9a-f]/g, char => 'abcdefghijklmnop'[parseInt(char, 16)]);
        const manifestPath = join(addon, 'manifest.json');
        const manifest = JSON.parse(await readFile(manifestPath, 'utf8'));
        manifest.key = key.toString('base64');
        await writeFile(manifestPath, JSON.stringify(manifest));
        allowlist = { allowed_origins: [`chrome-extension://${id}/`] };
      } else {
        manifestDirectory = requiredPath('EXT_NATIVE_MANIFEST_DIR');
        allowlist = { allowed_extensions: [firefoxId] };
      }
      allowed = join(base, 'reviewed-credential');
      denied = join(base, 'unapproved-credential');
      ledgerPath = join(base, 'ledger');
      for (const file of [allowed, denied]) {
        await writeFile(file, randomBytes(32).toString('base64url') + '\n', { mode: 0o600, flag: 'wx' });
      }
      const launcher = join(base, 'native-peer');
      const command = [executable, 'serve', ...args(allowed)].map(shellQuote).join(' ');
      await writeFile(launcher, `#!/bin/sh\nexport EXT_PLEDGE_LIBRARY=${shellQuote(pluginLibrary)}\nexec ${command}\n`, { mode: 0o700, flag: 'wx' });
      const manifestPath = join(manifestDirectory, hostName + '.json');
      await writeFile(manifestPath, JSON.stringify({
        name: hostName, description: 'Temporary Ext selected-browser acceptance peer', path: launcher,
        type: 'stdio', ...allowlist,
      }), { mode: 0o600, flag: 'wx' });
      installedManifest = manifestPath;
    },
    async connect({ fixture }) {
      assert.equal((await fixture({ action: 'native-connect' })).value, true);
      const reply = await until(async () => {
        const result = await invoke('capabilities', {}, allowed);
        if (result.error) throw new Error(result.error.message);
        return result.value;
      }, 'native Ext peer publication');
      assert.equal(reply.version, 'ext.web.selected/v1');
      assert.equal((await invoke('capabilities', {}, denied)).error?.code, 'denied');
    },
    call: (operation, input) => invoke(operation, input, allowed),
    async close() {
      if (installedManifest) await rm(installedManifest, { force: true });
    },
  };
}
