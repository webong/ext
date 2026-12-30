# Handoff by Universal Links and App Links

Two apps that share nothing, from different vendors as far as either platform can tell, call
each other through links on one HTTPS domain. The caller seals an `ext.io.pc/v1` request into a
link to the provider's path. The platform opens the provider, which opens the request, runs it and
seals its answer into a link to the caller's path. Neither app needs to be running first, and
nothing passes through the domain's server: the envelope travels in the link's fragment
(`#ext=…`), which nobody fetches.

| | Android (`android/`) | iOS (`ios/`) |
|---|---|---|
| Provider | `dev.ext.handoff.provider`, claims `https://<domain>/provider/` | the same |
| Caller | `dev.ext.handoff.caller`, claims `https://<domain>/caller/` | the same |
| Runs with | `scripts/mobile-peers-handoff-android.sh` | `scripts/mobile-peers-handoff-ios.sh` |
| Without a domain | the emulator, with both apps approved for a placeholder domain by `adb` | the Simulator, with this Mac standing in for the domain |
| Checks | a round trip; a stopped provider started by the link; a request sealed to another key gets no answer | the same, plus: the domain saw only the association file, and an app the file doesn't name is not opened |

## What Ext provides and what you provide

Ext provides everything inside the link:

- the envelopes: `HandoffPeer` / `HandoffCrypto` (Java) and `HandoffClient` / `HandoffResponder`
  (Swift). They seal with P-256 ECDH, HKDF-SHA256 and AES-256-GCM, and sign with ECDSA. Each
  envelope lives at most a minute, and each side keeps a replay cache.
- the engine's checks of the outer envelope, the request against the provider's descriptor, and
  the response against the request and the pinned descriptor digest;
- the `universal_link` binding (`{kind, url, publicKey}`) and `mobile.peer.select`, which picks it
  when the caller allows the switch to the foreground.

Ext needs no domain and runs none. You provide:

- **The domain.** It is yours, and each app claims a path on it. `EXT_HANDOFF_DOMAIN` is the one
  parameter both runs take. It goes into the Android intent filters (`-PhandoffDomain`), the iOS
  Associated Domains entitlement and each app's own URLs.
- **The two association files**, at `https://<domain>/.well-known/`, which `association.py` writes:

  ```sh
  examples/mobile-peers/handoff/association.py --out site --team-id <Apple Team ID> \
    --android-cert <SHA-256 of your signing certificate>
  # site/.well-known/apple-app-site-association and site/.well-known/assetlinks.json
  ```

  Serve them over HTTPS as `application/json`, with no redirect. Without `--android-cert`, it uses
  the debug keystore's certificate (`~/.android/debug.keystore`), which only debug builds carry.
  The list of apps and paths is at the top of the script: an app of your own puts its identifiers
  there.
- **The keys.** Each app makes a P-256 key on first run and keeps it. The example keeps it in the
  app's private files; a shipping app keeps it in the Android Keystore or the iOS Keychain.
  Java's `HandoffCrypto.IdentityKey(KeyPair)` takes a kept key pair.
- **The introduction.** A caller needs the provider's binding, meaning its URL and its public key,
  from pairing or from a directory. In the example, the test or the script plays that part and
  copies the binding the provider wrote.
- **Who may call.** The provider's `authorize` sees the key that signed the request. The example
  admits any caller to `example.echo/v1 echo`; a real provider keeps the keys the user approved and
  asks about a new one before answering.

## Running without a domain

```sh
scripts/mobile-peers-handoff-android.sh   # an emulator or device; starts an AVD if none is running
scripts/mobile-peers-handoff-ios.sh       # the iOS Simulator
```

**Android: this skips verification.** The apps are built for `peers.example.com`, which serves
no `assetlinks.json`, so Android cannot verify them. The test approves each app for the domain
by hand (`pm set-app-links --package <app> 2 <domain>`, state approved). That is for an emulator
(it has been run on API 34), never for a user's phone. Both apps can be approved for one domain, and each
gets the links on its own path. Only a real domain shows that verification works.

**iOS: the Mac stands in for the domain.** The script makes a CA for the run, a certificate for
`handoff.localhost` (which resolves to the Mac, and the Simulator shares its network) and a new
Simulator that trusts the CA (`simctl keychain add-root-cert`). It serves the association file
from `local_domain.py` on port 443, to this machine only. The apps claim
`applinks:handoff.localhost?mode=developer`, so iOS fetches the file from the domain itself and not
through Apple's CDN, which cannot reach it. The Simulator is deleted afterwards. This is iOS's own
verification against a domain that answers, not a bypass. What it checked on iOS 27.3:

- **An ad hoc signature is enough on the Simulator.** No team and no provisioning profile are
  needed. A device gets `application-identifier` and `com.apple.developer.team-identifier` from
  its profile, so on the Simulator the app states them itself (`*.simulator.entitlements`, with
  the made-up team `EXTEXAMPLE`). iOS matches that identifier against the file's `appIDs`. The same
  provider signed as another team is not opened by the link: that is check 5.
- **`?mode=developer` works on the Simulator** with no setting turned on.
- **iOS fetched the association file when the apps were installed**, and nothing else was ever
  requested from the domain: that is check 4.
- **Both apps open links with "only an app".** On Android that is
  `FLAG_ACTIVITY_REQUIRE_NON_BROWSER`; on iOS, `UIApplication.open(_:options:
  [.universalLinksOnly: true])`. With no app claiming the link, the call fails rather than open
  a browser. So a request never lands in a browser's history, and a passing run shows the link
  went from app to app.

On CI, the Android run is part of `runtime/android (peers-emulator)` (a pull request labelled
`platform:android` that changes it), and the iOS run is part of `runtime/darwin (swift)`.

## Running with your domain

Upload the two files `association.py` writes, then:

```sh
EXT_HANDOFF_DOMAIN=peers.yourdomain.dev scripts/mobile-peers-handoff-android.sh
EXT_HANDOFF_DOMAIN=peers.yourdomain.dev EXT_HANDOFF_TEAM=<Team ID> scripts/mobile-peers-handoff-ios.sh
```

On Android the test still approves the apps by hand. To see Android verify them itself, install
both apps, run `adb shell pm verify-app-links --re-verify dev.ext.handoff.provider` (and the same
for the caller), then `adb shell pm get-app-links dev.ext.handoff.provider`, which should say
`verified`. On iOS, the default is to go through Apple's CDN, which can take a while to pick up a
new file; `EXT_HANDOFF_LINK_MODE='?mode=developer'` fetches it from the domain directly.

**A real iPhone needs a paid team.** Associated Domains comes from the provisioning profile,
which a free personal team does not get. Set `DEVELOPMENT_TEAM` and `CODE_SIGN_STYLE: Automatic` in
`ios/project.yml`, drop `CODE_SIGN_IDENTITY`, and set `EXT_HANDOFF_TEAM` to the same team. A device
build uses `Provider.entitlements` / `Caller.entitlements`, which claim only the domain.

## What a handoff can't do

- **The provider comes to the front.** That is the price of reaching an app that isn't running,
  so the caller has to allow it (`allowForegroundSwitch`) and the user sees the switch. For calls
  that must stay in the background, see [the lifetime guide](../../../docs/mobile-peer-lifetime.md).
- **One request and one answer, each at most 32 KiB in its envelope.** Anything longer needs a
  session.
- **Pending requests live in memory.** A caller restarted before the answer arrives drops it
  (`unexpected_answer` in the iOS example), and the caller has to ask again.
