# ADR: Mobile app-to-app peers (`ext.io.pc/v1`)

Status: accepted and implemented (Layer 0 C services, Apple `ExtPeerMobile`, Android/JVM `io.ext.peer` and `io.ext.peer.android`).

## Problem

Desktop `LivePeer` ([native live-peer interface](live-peer-native-interface.md)) relies on three OS properties that mobile sandboxes intentionally withhold:

1. Multiple independent apps running as the same OS user with access to a shared filesystem (`lib/ledger`).
2. Long-lived background processes serving Unix domain sockets or named pipes on demand.
3. OS-verified caller credentials on arbitrary local sockets (`getpeereid` / `SO_PEERCRED` / pipe SIDs).

At the same time, Ext on mobile must let **every** app remain self-sufficient:

- Standalone apps run portable addons in-process over WebAssembly (`ExtWasmWebView`, `ExtWasmWamr`; see [mobile Wasm ADR](adr-mobile-wasm.md)).
- Apps talk directly to other installed apps over native OS transports without needing any central daemon.
- A user-installed facilitator app (for example, higher-layer products such as `xallet/pos` serving apps like `webong/cymonkey`) may provide shared addons, consent, directory introductions, or desktop bridging purely as **another Ext peer** serving standard contracts. Nothing in `lib/` or `pkg/` names, requires, or defaults to any specific facilitator app.

## Decision: Five-transport mobile model

All transports carry the same `ext.io.pc/v1` descriptors, requests, responses, error codes, and deadlines. Each transport reports its honest execution properties so `mobile.peer.select` never hides a foreground app switch or streaming limitation.

| Transport | `kind` | OS | Cross-vendor | Wakes stopped app | Foreground switch | Streaming | Boundary | Peer authentication |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| In-process Wasm | `wasm_local` | iOS, Android | Portable Wasm | N/A | No | No | `runtime` | Package digest + host trust |
| Android Bound Service (unary) | `android_binder` (`supportsFd: false`) | Android | Yes | Yes | No (consent via `PendingIntent`) | No (`<= 256 KiB`) | `process` | OS `Binder.getCallingUid()` + APK signing cert SHA-256 |
| Android Bound Service (socketpair) | `android_binder` (`supportsFd: true`) | Android | Yes | Yes | No (consent via `PendingIntent`) | Yes (`JsonLine` over `ParcelFileDescriptor`) | `process` | OS `Binder.getCallingUid()` + APK signing cert SHA-256 |
| iOS App Group | `ios_app_group` | iOS (macOS tests) | Same Apple Team only | Active processes only | No | Yes (Unix socket) | `process` | OS App Group entitlement + `getpeereid` |
| Universal / App Link handoff | `universal_link` | iOS, Android | Yes | Yes | Yes | No (`<= 32 KiB` outer) | `process` | Verified HTTPS domain (AASA / `assetlinks.json`) + P-256 signature |
| Paired Session Socket | `paired_session` | iOS, Android | Yes (after pairing) | Active sessions only | No | Yes (length-prefixed) | `process` | Mutual P-256 handshake + pairing token + C-validated loopback `Endpoint` |

Default selection precedence in `mobile.peer.select` when a caller omits `policy.preferredTransports`:

```
android_binder -> ios_app_group -> paired_session -> universal_link -> wasm_local
```

What each transport needs to be running, and why Ext keeps no provider alive with a VPN or screen-share extension, is in [mobile peer lifetime](mobile-peer-lifetime.md). [`examples/mobile-peers`](../examples/mobile-peers/README.md) runs two Android apps over Binder and two iOS apps over an App Group, through the provider being woken (Android) and ended (iOS), and on each platform another vendor's app reaching the provider through the user's service, which wakes it with a push (APNs on iOS, FCM on Android, each played on the Mac).

Selection is fail-closed:
- No candidate matching the contract, operation, and optional `identity`/`provider` returns `not_found`.
- Matching candidates rejected by `preferredTransports`, `allowForegroundSwitch`, `requireStreaming`, or `allowedBoundaries` return `denied`.
- More than one admitted candidate at the highest precedence tier returns `ambiguous`; Ext never selects by product or package name.

## Cryptography decision

Handoff envelopes and paired session sockets use **P-256 (ECDH + ECDSA-SHA256 DER) + RFC 5869 HKDF-SHA256 + AES-256-GCM**:

- **Apple (iOS 13+ / macOS 12+):** `CryptoKit` (`P256.KeyAgreement`, `P256.Signing`, `HKDF<SHA256>`, `AES.GCM`).
- **Android (API 24+) / JDK 17:** Standard JCA (`secp256r1`, `ECDH`, `SHA256withECDSA`, `HmacSHA256`, `AES/GCM/NoPadding`).

This avoids adding any vendored third-party C cryptographic library to `lib/pledge`, keeps binary size minimal, supports hardware-backed keys on both OSes, and achieves byte-for-byte cross-language interoperability between Swift and Java.

`scripts/mobile-peer-interop.sh` holds the two to that, and `runtime/swift` runs it. A JSON-line `MobilePeerDriver` for each SDK (`tests/crosslang/testdata/peer-swift` and `pkg/ext-android/src/test/java/io/ext/peer`) is driven by `scripts/check-mobile-peer-interop.py` through a handoff and a paired session in every direction, Swift and Java each as caller and as provider and each with itself. Each direction also checks that a replayed handoff is denied and that a client pinning the wrong server key is refused.

### Handoff wire format (`#ext=<base64url>`)

- Public keys (`senderPub`, `epk`, `publicKey`) are 65-byte uncompressed SEC1 points (`0x04 || X || Y`) encoded as 87-character unpadded base64url.
- ECDH shared secret derives 44 bytes via HKDF-SHA256:
  - `salt = UTF8(nonce)`
  - `info = UTF8("ext.handoff/v1|" + kind + "|" + id + "|" + epk + "|" + recipientPub)`
  - bytes `0..31`: AES-256 key; bytes `32..43`: 12-byte GCM nonce.
- AAD: `UTF8("ext.handoff/v1|" + kind + "|" + id + "|" + nonce + "|" + expiresAt + "|" + (callback ?? "") + "|" + epk + "|" + senderPub)`.
- `ciphertext`: unpadded base64url of `gcmCiphertext || gcmTag` (16-byte tag).
- `sig`: unpadded base64url ASN.1 DER ECDSA-SHA256 signature over `UTF8("ext.handoff.sig/v1|" + aad + "|" + ciphertext)`.
- Transport URL: `https://<host><path>#ext=<base64url(outerJSON)>`.

### Paired session wire format (4-byte big-endian length prefix)

- Handshake message 1 (client -> server): JSON `{"v":1,"token","clientPub","clientEpk","clientNonce","sig"}`, where `sig` signs `"ext.session.c2s/v1|" + token + "|" + clientPub + "|" + clientEpk + "|" + clientNonce + "|" + expectedServerPub`.
- Handshake message 2 (server -> client): JSON `{"v":1,"serverPub","serverEpk","serverNonce","sig"}`, where `sig` signs `"ext.session.s2c/v1|" + token + "|" + clientPub + "|" + clientEpk + "|" + clientNonce + "|" + serverPub + "|" + serverEpk + "|" + serverNonce`.
- Directional AES-256-GCM keys via HKDF-SHA256 over `ECDH(clientEpk, serverEpk)`:
  - `salt = SHA256(UTF8(token + "|" + clientNonce + "|" + serverNonce))`
  - `info = "ext.session/v1|c2s"` (32 bytes) and `"ext.session/v1|s2c"` (32 bytes).
- Data frames use 12-byte GCM nonce `0x00000000 || BE64(seq)` starting at `seq = 1` (strictly monotonic per direction) and AAD = `BE64(seq)`, carrying `{"op":"descriptor"}` or `{"op":"call","request":...}` and their responses.

## Security invariants

1. **HTTPS-only Universal Links / App Links:** Bare custom URL schemes are rejected (`denied`) because any app can register and hijack them. Envelopes travel exclusively in the URL fragment (`#ext=`) so fallback HTTPS web servers never receive encrypted request payloads when the target app is not installed.
2. **Replay and expiry enforcement:** Outer and inner handoff envelopes require short bounded expiry (default 60 s, cap 300 s) and a 16..128 byte URL-safe nonce. Both clients and responders enforce a bounded `(senderPub, nonce)` replay cache.
3. **Android Binder caller identity and BAL-safe consent:** Every `onTransact` verifies `Binder.getCallingUid()`, resolves package names and APK signing certificate SHA-256 digests (`GET_SIGNING_CERTIFICATES` on API 28+, guarded `GET_SIGNATURES` fallback on API 24-27), and calls owner `authorize`. Because Android 10+ blocks background services from launching activities, services return `STATUS_APPROVAL_REQUIRED` with a `PendingIntent` so the foreground caller triggers user consent and retries. Clients verify the target package's pinned signing certificate before calling `bindService`.
4. **Android socketpair streaming:** `TX_OPEN_SESSION` creates an anonymous `ParcelFileDescriptor.createSocketPair(SOCK_STREAM)` and runs `io.ext.guest.JsonLine` directly over it, giving full 24 MiB frames, progress, and reverse calls with zero TCP ports and immediate EOF on process death.
5. **iOS App Group safety:** `AppGroupLedger` guards mutating `lib/ledger` calls on iOS with `ProcessInfo.processInfo.performExpiringActivity(withReason:using:)` so iOS cannot suspend the app or extension while `flock` is held (`0xdead10cc`). `AppGroupSocketServer` enforces Darwin's `< 104`-byte `sun_path` limit, `0700` directory mode, `SO_NOSIGPIPE`, and `getpeereid(fd) == geteuid()`. `AppGroupSocketClient` finds a provider's socket from its binding's directory (`sockets(in:)`) and bounds each exchange (10 s by default, `timeout`), because a suspended provider may still hold a listening socket that accepts nothing. `lib/pledge`'s `ext_peer_listen_in(dir, out)` (and `socket_dir` in described `peer` server config) uses compact `%s/p-XXXXXX/s` paths for the same reason. A device's App Group container (`/private/var/mobile/Containers/Shared/AppGroup/<UUID>`, about 83 bytes) leaves room for the socket; the iOS Simulator's sits under the host's home directory and does not, so `AppGroupSocketServer` refuses it with `invalid` and the transport cannot be tried there. Darwin's `bindat`/`connectat`, which would lift the limit, are not public iOS API.
6. **Paired session socket hardening:** Servers bind strictly to `127.0.0.1:0` (ephemeral port), validate endpoints through C `endpoint.validate`, and require mutual P-256 ECDSA authentication plus the pairing token inside a binary length-prefixed protocol — preventing browser `fetch()` CSRF and DNS-rebinding attacks.

## Shared C pure services (`lib/pledge`)

All five pure JSON services live in `lib/pledge/src/services.c`, are described in `lib/pledge/interface.json`, documented in `lib/pledge/services.md`, and pinned by `lib/pledge/testdata/v1/mobile-peer-cases.json`:

1. `handoff.outer.validate`: strict outer envelope shape, base64url P-256 key and signature format, HTTPS-only callback (`denied` for non-HTTPS), byte limit (`<= 32768`), expiry (`expired`), and max lifetime (`invalid`).
2. `handoff.request.validate`: inner handoff request shape, `caller` callback/key, `target` identity/contract/operation, correlation with embedded `ext.io.pc/v1` request (`mismatch`), optional validation against a supplied `Descriptor`, and expiry.
3. `handoff.response.validate`: inner handoff response correlation with `requestID`, `nonce`, and optional `expectedDescriptorDigest` (`mismatch`), `ext.io.pc/v1` response validation, and expiry.
4. `mobile.peer.binding.validate`: durable peer binding validation covering all five transport kinds (`android_binder`, `universal_link`, `ios_app_group`, `paired_session`, `wasm_local`), optional `introducedBy` provenance, non-HTTPS/non-loopback denial, and compact iOS `socketRelDir` (`<= 8` safe chars).
5. `mobile.peer.select`: policy-filtered, fail-closed selection across candidates (`ok`, `not_found`, `denied`, `ambiguous`, `invalid`).

## Optional directory / introducer pattern (`ext.peer.directory/v1`)

Any app (including a user-installed facilitator app) may expose a standard `ext.peer.directory/v1` contract returning `MobilePeerBinding` records with `introducedBy` set to its own `Identity`. Consumers record returned bindings in their own local `AppGroupLedger` or store as **observations**; an introduction never delegates trust or bypasses per-peer review and consent. The records are not signed: the authenticated channel to the directory proves who introduced them, and each binding's own transport pins prove the peer at first contact. [The directory contract](peer-directory.md) sets out the operation, the consumer's checks and why. The engine checks both sides (`peer.directory.*`), `mobile.peer.select` never lets an introduction stand in for a first-hand binding, and each SDK serves and checks it as `PeerDirectory`. Its fixtures are in `tests/fixtures/peer/directory/v1`.
