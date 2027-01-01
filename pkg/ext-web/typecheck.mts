import { createScopedStorage, createScriptRegistry, createRuleRegistry } from './workspace.mjs';
import { createUserscriptRegistry } from './userscripts.mjs';
import { createPageBridgeClient } from './bridge.mjs';
import { createExtensionManager, type ExtensionInfo } from './native.mjs';
import { createThemeManifest, createThemeController } from './themes.mjs';
import { createSelectedDocument, createSelectedTabPeer, type SelectedBrowser } from './selected.mjs';
import { connectSelectedNativePeer } from './selected-native.mjs';
import { createSelectedVideoOperations } from './video.mjs';

declare const storage: { get(keys: string | string[]): Promise<Record<string, unknown>>; set(values: Record<string, unknown>): Promise<void>; remove(keys: string[]): Promise<void> };
declare const scripting: { registerContentScripts(value: Record<string, unknown>[]): Promise<void>; unregisterContentScripts(value: { ids: string[] }): Promise<void> };
declare const network: { getDynamicRules(): Promise<Record<string, unknown>[]>; updateDynamicRules(value: { removeRuleIds: number[]; addRules?: Record<string, unknown>[] }): Promise<void> };
declare const target: { addEventListener(type: 'message', listener: (event: any) => void): void; removeEventListener(type: 'message', listener: (event: any) => void): void; postMessage(value: unknown, origin: string): void };

const scoped = createScopedStorage({ storage, namespace: 'example' });
const scripts = createScriptRegistry({ scripting, namespace: 'example', assetPrefix: 'assets/example/' });
void scripts.registerMany([{ id: 'main', matches: ['https://example.com/*'], excludeMatches: ['https://example.com/private/*'], files: ['assets/example/main.js'] }]);
const rules = createRuleRegistry({ network, storage, namespace: 'example' });
const client = createPageBridgeClient({ target, channel: 'example.page' });
const info: ExtensionInfo = { id: 'extension', name: 'Example', version: '1', enabled: true };
void scoped; void scripts; void rules; void client; void info;
const manager = createExtensionManager({ setEnabled: async () => {}, uninstall: async () => {} });
void manager.setEnabled('guest@example.org', true);
const theme = createThemeManifest({ name: 'Night', version: '1.0.0', colors: { frame: [10, 20, 30] } });
const controller = createThemeController({ update: async () => {}, reset: async () => {} });
void theme; void controller.apply(theme.theme);
createUserscriptRegistry({ native: { getScripts: async () => [], register: async () => {}, update: async () => {}, unregister: async () => {} }, storage, namespace: 'example', prepare: () => ({ id: 'script', revision: '1', enabled: true, registration: { id: 'generated' } }), authorize: async () => {} });

declare const selectedBrowser: SelectedBrowser;
const selected = createSelectedTabPeer({ browser: selectedBrowser, authorize: caller => caller === 'native:example' });
const native = connectSelectedNativePeer({ hostName: 'com.example.peer', caller: 'native:example', methods: ['capabilities'], peer: selected });
void selected.select({ tabId: 5, origin: 'https://example.com', caller: 'native:example' });
void native;

declare const runtime: Parameters<typeof createSelectedDocument>[0]['runtime'];
const selectedDocument = createSelectedDocument({ runtime, document,
  createOperations: () => createSelectedVideoOperations({ document, navigator }) });
selectedDocument.close();

import { createCookieReader } from './cookies.mjs';
import { createSiteBlocker } from './blocking.mjs';
import { createVideoMotion } from './motion.mjs';
import { createReaderView } from './native.mjs';
import { createUserscriptHub } from './userscripts.mjs';
import { installMemoryStorage } from './bridge.mjs';

declare const video: HTMLVideoElement;
const cookie: Promise<string> = createCookieReader().read({ storeId: '0', sites: ['https://example.com/'], names: ['a'] }).then(rows => rows[0].value);
const blocked: Promise<boolean> = createSiteBlocker({ network, storage, namespace: 'blocking', domains: ['tracker.example'] }).set('https://example.com/', true, { check() {} });
createVideoMotion(video, { onSample: ({ movement }) => movement.toFixed(2) }).start();
const readerOn: Promise<boolean> = createReaderView().get(1).then(state => state.enabled);
const total: Promise<number> = createUserscriptHub({ channel: 'example', authorize: () => true }).call<number>('script', 1, 'sum');
installMemoryStorage();
void cookie; void blocked; void readerOn; void total;
