# ext-web

`ext-web` is a standalone package for browser extension peers. An extension
can host methods, consume methods from another extension, or do both. It uses
extension runtime ports and requires no framework or ext plugin engine.

## Installing

The package is private and is not on the npm registry. Each release `ext-web-vX.Y.Z` attaches
`ext-web-X.Y.Z.tgz` and `checksums.txt` to its GitHub release. Install the downloaded file or its URL:

```sh
npm install https://github.com/webong/ext/releases/download/ext-web-vX.Y.Z/ext-web-X.Y.Z.tgz
```

Check the file against `checksums.txt` first. The entry points are `ext-web`, `ext-web/native`,
`ext-web/themes`, `ext-web/workspace`, `ext-web/userscripts`, `ext-web/bridge`,
`ext-web/selected`, `ext-web/selected-native`, `ext-web/video`, `ext-web/motion`,
`ext-web/cookies` and `ext-web/blocking`.

`createHost({ admit, methods })` listens for external peers. `admit(sender)`
receives the browser-supplied sender ID and must explicitly accept it.
`createGuest({ hostId, methods })` connects to a configured host ID. Both return
`start()` and `stop()` methods; constructing a peer performs no browser action.
Methods provide `validateInput`, `validateOutput`, and `handle` functions.
`authorize` can reject individual calls with `PeerError('denied', message)`.

`createSpoke({ name, hostId })` adds extension registration and state replay to
the guest connection. It sends a `register` state message when connected and an
`update` message after `updateState(patch)`. The host receives both through
`onState(sender, value)`, with the browser-supplied sender ID. Builders can pass
`discover()` instead of `hostId`; the spoke periodically checks for a new host
and reconnects when it changes. `discoverExtension(match)` is an optional helper
for applications that have requested the browser's `management` permission.
The application supplies the match rule, admission policy, and event meaning.
For an acknowledged event, expose a host method and call it with `spoke.call()`;
`spoke.event()` is one-way.

`createHub({ admit })` maintains a registry from those registration and update
messages. `hub.spokes()` returns detached snapshots keyed by browser-supplied
extension ID; disconnected spokes leave the registry. Host and spoke methods
remain available for bidirectional calls. A product such as Xallet or Cymonkey
can wrap these APIs with its own identity, permissions, UI, and event routing.

## Browser-native helpers

Import `createExtensionCatalog`, `createExtensionManager`, and
`createTabMessenger` from `ext-web/native`. The catalog uses the in-browser
`management` API
to list and describe extensions and watch installed, enabled, disabled, and
uninstalled changes. It is read-only and requires the browser's `management`
permission. Watchers return a cleanup function.

The manager calls `management.setEnabled`, `uninstall`, and
`getPermissionWarningsById` for an explicit extension ID. Call `setEnabled` or
`uninstall` directly from a user action; the browser may require that gesture
and may show confirmation UI. The library does not bypass browser restrictions
or choose which extensions to manage. Firefox currently restricts
`setEnabled` for regular extensions, so callers must handle a browser rejection.
There is no general in-extension API here to install arbitrary extensions;
Firefox's `management.install` is limited to signed themes.

The tab messenger sends a bounded JSON message to an explicit tab ID. Builders
may supply `attach(tabId)` and `isMissingReceiver(error)` to install their own
content receiver and retry once when it is absent. Attachment is limited to
HTTP(S) tabs. The builder decides which tab to target, which content script to
attach, and which methods to expose. These helpers do not select an active tab
or grant permissions.

```js
import { createExtensionCatalog, createExtensionManager, createTabMessenger } from 'ext-web/native';

const catalog = createExtensionCatalog(browser.management);
const manager = createExtensionManager(browser.management);
const stopWatching = catalog.watch(change => console.log(change));
// Inside a button click handler, after your application authorizes this ID:
await manager.setEnabled(extensionId, false);
const tabs = createTabMessenger({ tabs: browser.tabs });
const reply = await tabs.send(tabId, { channel: 'my-extension', type: 'ping' });
stopWatching();
```

`createReaderView()` reads and sets Reader View of an explicit tab, and answers once the browser shows it.
Only Firefox has it for extensions; elsewhere the constructor throws `unavailable`.

## Extension workspace mechanisms

`ext-web/workspace` provides three independent native helpers. Each accepts
browser APIs supplied by the integrating extension:

- `createScopedStorage({storage, namespace})` isolates keys for independent
  features sharing an extension's storage area.
- `createScriptRegistry({scripting, namespace, assetPrefix})` registers and
  removes packaged content scripts under collision-resistant scoped IDs. Files
  must stay under the supplied asset prefix. `registerMany` validates the whole
  batch and submits it in one browser call; optional `excludeMatches` are
  preserved.
- `createRuleRegistry({network, storage, namespace})` records ownership of
  dynamic network-rule IDs and refuses changes by another namespace. It reads
  the current rules before mutation so a failed ownership save can restore the
  previous browser rules. `list()` returns the namespace's own rules, and a
  `check` option can stop a change just before it is made.

The caller owns permission requests, manifest declarations, asset review,
rule meaning, and selecting which pages or tabs receive behavior. The helpers
do not run scripts from remote URLs.

## Selected documents

`ext-web/selected` gives a reviewed caller a lease on one explicitly selected
tab document. It exposes packaged scripts and tab-scoped network rules through
extension peer messaging. `ext-web/selected-native` connects the same operations
to a local Ext host through the browser's Native Messaging permission. See the
[selected browser document guide](SELECTED_TAB.md).

`ext-web/video` adds bounded observations and gesture-driven fullscreen for one
video in that document. See the [selected video guide](SELECTED_VIDEO.md).

`ext-web/motion` measures how much a video's picture changes while it plays. Run it in the video's document.
It reports a number from 0 to 1 for at most every 75 ms of video, and never a frame. `onReset` says that a
pause, a seek or a gap broke the movement off. A video the document may not read, such as one from another
site without CORS, ends with `denied`.

```js
import { createVideoMotion } from 'ext-web/motion';

const motion = createVideoMotion(video, {
  onSample: ({ mediaTime, movement }) => show(mediaTime, movement),
  onReset: () => show(null, 0),
  onEnd: error => finish(error),
});
motion.start();
```

## Cookies

`ext-web/cookies` reads named cookies of named sites from one cookie store, HttpOnly ones too. It needs the
`cookies` permission, and asks for it and the sites when they are optional. Call `read` in the click that
agreed: Firefox refuses a permission prompt anywhere else. A cookie outside the selection fails the whole
read. The caller decides who may ask, and where the values go.

```js
import { createCookieReader } from 'ext-web/cookies';

const reader = createCookieReader();
const selection = { storeId, tabId, sites: ['https://example.com/'], names: ['session'] };
show(reader.describe(selection)); // what will be read, and the permissions it needs
button.onclick = async () => {
  const cookies = await reader.read(selection, { check: requireSameTab });
};
```

Set `partitions` or `firstPartyDomains` only for a browser whose `cookies.getAll` filters by them.

## Site blocking

`ext-web/blocking` blocks requests from the sites a person enables to a list of third-party domains that the
caller supplies. It needs `declarativeNetRequest` and `storage`. The browser holds one rule, which lasts until
the last site is disabled. A site covers its subdomains, and page navigation is never blocked.

```js
import { createSiteBlocker } from 'ext-web/blocking';

const blocker = createSiteBlocker({
  network: browser.declarativeNetRequest, storage: browser.storage.local,
  namespace: 'site-blocking', domains: reviewedTrackerDomains,
});
await blocker.set(tab.url, true);
await blocker.enabled(tab.url);
```

## Themes

`ext-web/themes` creates a color-and-image theme object, builds a static
Manifest V3 theme manifest, and applies a live theme where the browser exposes
`browser.theme`. Colors use RGB arrays and images use packaged relative paths.
`npm run build:examples` in `examples/web/extensions` creates a color-only static theme in `dist/theme`.

```js
import { createThemeManifest, createThemeController } from 'ext-web/themes';

const manifest = createThemeManifest({
  name: 'Night', version: '1.0.0', geckoId: 'night@example.org',
  colors: { frame: [24, 32, 54], tab_background_text: [255, 255, 255] },
});
const controller = createThemeController(browser.theme);
await controller.apply(manifest.theme);
```

Live themes require Firefox's `theme` permission and API; unsupported browsers
report `unavailable`. A static theme is a separate add-on artifact that still
needs signing and distribution.

## Userscripts and bridges

`ext-web/userscripts` reconciles browser-native userscript registrations
with a caller-owned catalog. `createUserscriptRegistry` requires `prepare` to
produce a reviewed registration plan and `authorize` before changes. It binds
registration IDs to a namespace and restores missing registrations after a
browser restart. A registration ID is the namespaced prefix followed by the
script ID, with `.` and `_` escaped to three characters each, and is limited to
128 characters. The portable rules allow a script ID of 128 characters, so the
longest ID the registry can register depends on its namespace;
`registrationId(id)` throws before anything is registered, and a `prepare`
hook can call it to refuse such a script early. Portable userscript metadata
and preparation remain in `src/ctx/web/artifact/userscript`.

`createUserscriptHub` calls the actions of a running userscript and receives its events, over the ports of
`runtime.onUserScriptConnect`. `authorize` decides whether a port speaks for the script and tab it names.
`connectUserscript` is the script's end. Chrome gives scripts a port only after
`chrome.userScripts.configureWorld({ messaging: true })`.

```js
const hub = createUserscriptHub({ channel: 'example.userscript', authorize: isInstalled, onEvent });
chrome.runtime.onUserScriptConnect.addListener(port => hub.attach(port));
await hub.call('reader', tabId, 'scroll', { to: 'top' });

// In the userscript:
connectUserscript({ port: chrome.runtime.connect(), channel: 'example.userscript', scriptId: 'reader',
  actions: { scroll: ({ to }) => scrollPage(to) } });
```

`ext-web/bridge` provides a nonce-bound `MessagePort` handshake for a
caller-created sandbox page, plus a page-visible request bridge. The sandbox
caller creates the frame, supplies a fresh random nonce, and owns its content
and permission policy. The page bridge exposes only methods in the caller's
allowlist; any script on that page can invoke those methods, so they must be
safe for page use. `installMemoryStorage()` gives a sandbox page, whose origin is opaque, a `localStorage` and
`sessionStorage` that last as long as the page. These APIs carry no Cymonkey or Xallet command vocabulary.

## Host and guest examples

Run `npm run build:examples` in [examples/web/extensions](../../examples/web/extensions). The output contains independently
loadable `dist/host` and `dist/guest` Chromium MV3 extensions, plus
`dist/firefox-host` and `dist/firefox-guest` Firefox MV3 extensions. The Firefox
builds use background modules and the `browser` API. Their fixed add-on IDs are
`ext-peer-host@example.org` and `ext-peer-guest@example.org`.

For Chromium, load `dist/host` and `dist/guest` in `chrome://extensions` with
Developer mode. Copy each extension ID into the other extension's popup: admit
the guest in the host popup, then connect in the guest popup.

In Firefox, open `about:debugging#/runtime/this-firefox` and load each Firefox
directory's `manifest.json` as a temporary add-on. In the host popup, admit
`ext-peer-guest@example.org`; in the guest popup, connect to
`ext-peer-host@example.org`. Check the guest's status and greeting, try the
denied method, then call the guest echo from the host. Temporary add-ons are
removed when Firefox restarts. The examples require no `management` permission.
Reloading either extension exercises reconnection. Run `npm test` in `pkg/ext-web` for the
protocol harness. The examples use only the `storage` permission.

`src/ctx/web/artifact/extension` can inspect and package these built directories for an
external installation workflow. Browser installation and activation are supplied
by the selected browser adapter; the embedded JavaScript peer library does not
call those Go APIs. The `runtime/web` CI job builds the examples and runs
`TestExtWebExamplesPackage` from that Go package against them; locally, run it from
`src/ctx/web` after `npm run build:examples` with `go test ./artifact/extension -run TestExtWebExamplesPackage`.

The package accepts either `browser.runtime` or `chrome.runtime`, or an injected
runtime. The current examples passed automated host/guest checks in Firefox 159
and Chrome for Testing 156, including host and guest background restarts. See
the [browser compatibility checks](COMPATIBILITY.md).

This package is owned by ext. It lives in `pkg/ext-web`, named for the platform it runs
on the way `pkg/ext-darwin` and `pkg/ext-android` are, and it is not a plugin SDK
(`pkg/ext-ts` is). It is built and tested with Node, depends on no Go code and not on
the plugin engine, and stays `private: true` under the name `ext-web` until a registry
is chosen. The Go side that inspects and packages what it builds is
[`src/ctx/web/artifact/extension`](../../src/ctx/web/artifact/extension). Products such
as Cymonkey and Xallet consume it.
