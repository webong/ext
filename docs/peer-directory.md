# `ext.peer.directory/v1`: introducing mobile peers

Status: built. The contract's schema and cases are in
[tests/fixtures/peer/directory/v1](../tests/fixtures/peer/directory/v1/README.md) (`contract.json`,
`schema.json`, `cases.json`), like every other contract
([contract normalization](adr-contract-normalization.md)). The engine holds the rules
(`lib/pledge/services.md`):

- `peer.directory.request.validate` checks a `list` request;
- `peer.directory.answer` is the directory's side: it filters, bounds and introduces in its own name;
- `peer.directory.result.check` is the consumer's side: steps 1 to 3 below;
- `mobile.peer.select` applies step 4 (see [Conflicts](#conflicts)).

Each mobile SDK wraps them as `PeerDirectory`: `ExtPeerMobile` in Swift, `io.ext.peer` in Java.

- **A directory** declares `PeerDirectory.contract` and serves `list` with
  `PeerDirectory.handler(directory:records:)`, given its own identity and the records it knows.
  The handler refuses a request over 4 KiB (`too_large`) or a malformed one (`invalid`).
- **A consumer** calls `list` over its binding to the directory, then passes the answer to
  `PeerDirectory.introductions`. It gets the checked records back, or `invalid` or `mismatch`.

## What it is for

On a phone, an app finds a peer in one of two ways. It may bind to the peer first-hand: it pairs
with it, queries a Binder service it already knows, or reads its own App Group. Or another app may
tell it about the peer. `ext.peer.directory/v1` is the second way. A directory is any app that
serves the contract. It might be a facilitator app the user installed, a launcher, or a peer that
knows its siblings. It answers with the `MobilePeerBinding` records it knows
([mobile peers](adr-mobile-peers.md)), and each record names the directory in `introducedBy`.

A directory introduces. It does not vouch. Whatever a consumer learns from one is an observation it
must check, review and consent to itself. Nothing in `lib/` or `pkg/` names a directory, prefers
one, or needs one: a consumer with no directory still finds peers first-hand.

The desktop directory of live peers ([native live-peer interface](live-peer-native-interface.md))
serves a different purpose. On the desktop the directory belongs to the caller: the `peer` object
forwards `peer_list`, `peer_publish` and `peer_withdraw` to the host's own store, and that directory
may also select. On a phone the directory is another app, so this contract only lists. Selection,
with its policy, stays with the consumer, which runs `mobile.peer.select` over what it has checked.

## The directory is a peer

A consumer reaches a directory the same way it reaches any peer. It holds a binding to the
directory, made first-hand or introduced and later reviewed. It connects over that binding's
transport, which authenticates the directory by the transport's own means. Then it calls `list`
over `ext.io.pc/v1`. The directory's identity is therefore the `identity` of the consumer's own
binding to it. A consumer uses that identity, not anything the directory says about itself.

`list` is unary, so the directory may be served over any of the five transports, `universal_link`
included. A directory reached by a handoff has to fit its response inside the handoff's 32 KiB
outer envelope, and does so by truncating (see below).

## Operation `list`

Request, every field optional:

```json
{
  "contract": {"name": "example.echo", "version": "v1"},
  "operation": "echo",
  "identity": {"id": "example.alpha/svc", "revision": "1"},
  "transports": ["android_binder", "universal_link"],
  "limit": 32
}
```

- `contract`, `operation` and `identity` filter by the same rules as a `mobile.peer.select`
  requirement. `operation` needs `contract`.
- `transports` is 1..5 distinct transport kinds. Absent means any kind.
- `limit` is 1..64 and defaults to 32.
- Unknown fields are `invalid`, and the request is at most 4 KiB (`too_large`).

Result:

```json
{
  "bindings": [ {"version": 1, "identity": {}, "descriptorDigest": "", "contracts": [], "transport": {}, "introducedBy": {}} ],
  "truncated": false
}
```

- `bindings` holds 0..`limit` records. Each one is a valid `MobilePeerBinding` (the record
  `mobile.peer.binding.validate` accepts), and `introducedBy` is required in it.
- When no peer matches, the result is `bindings: []`, not `not_found`. Finding nothing is an
  answer, and `not_found` comes from the consumer's own `mobile.peer.select`.
- `truncated` is true when the directory held more matches than it returned, whether because of
  `limit` or because its transport could carry no more. Pages are not part of v1. A consumer that
  gets `truncated` narrows its filter, so the directory keeps no per-consumer state.
- Records appear in no promised order. A consumer must never treat the first one as the
  directory's recommendation.

Errors, from the shared vocabulary: `invalid` (a bad request), `denied` (the directory will not
answer this consumer), `too_large` (the request), `busy`, `timeout` and `canceled`. A directory
that does not serve a transport kind named in `transports` just returns none of that kind.

## What the consumer does with the answer

A consumer applies these checks to every result before it records any of it. In v1 a result is
taken or refused as a whole, so a directory that serves one bad record serves nothing.

1. **Validate.** Each record must pass `mobile.peer.binding.validate` and must carry
   `introducedBy`. Otherwise the result is `invalid`.
2. **Provenance.** Each record's `introducedBy` must equal the identity of the consumer's binding
   to the directory, `id` and `revision` both. Otherwise the result is `mismatch`. A directory may
   not pass on a third party's introduction under that party's name. It introduces only in its own
   name.
3. **Filter.** A record that does not match the request (another contract, operation, identity or
   transport kind) is `mismatch`, because a directory that ignores the filter is broken.
4. **Record as an observation.** The consumer keeps each record in its own store, such as
   `AppGroupLedger` or the `ext.peer` namespace of `lib/ledger`, marked as introduced by the
   directory and observed at that time. An introduction never replaces a binding the consumer made
   first-hand. When an introduced record names an identity the consumer already holds first-hand
   with different transport pins (another signing certificate, public key, App Group or package),
   it is a conflict: the consumer keeps both, never uses the introduced one in place of the
   first-hand one, and reports `mismatch` if asked to pick between them. When two directories
   introduce different records for one identity, both are kept, and `mobile.peer.select` over
   them is `ambiguous` until the user chooses. [Conflicts](#conflicts) sets out how
   `mobile.peer.select` decides.
5. **First contact.** Before its first use of an introduced binding, the consumer connects over
   the binding's transport, which authenticates the peer against the binding's own pins. It then
   reads the peer's descriptor and compares its digest with `descriptorDigest`. If the transport
   refuses or the digests differ (`mismatch`), the consumer drops the observation.
6. **Review and consent.** The peer then goes through the same per-peer review and consent as a
   peer found first-hand. The review shows what the transport verified, not just the identity the
   record claims (see below).
7. **Forget the directory.** Revoking a directory drops every introduction it made that the user
   has not yet approved. Peers the user has approved stay approved, because that approval was
   never the directory's to give.

## Conflicts

`mobile.peer.select` compares records per transport kind, because pins belong to a kind: a
signing certificate pins Binder and a domain and key pin a handoff. A record of another kind is
another route to the same peer, not a rival to it. A peer the consumer holds first-hand over
Binder may also be introduced over a Universal Link, and the policy chooses between the two
routes as it would between first-hand ones.

For one identity and one kind, among the candidates that meet the requirement:

| Candidates | `mobile.peer.select` |
| --- | --- |
| An introduced record equal to a first-hand one | The introduced one adds nothing and is skipped |
| An introduced record whose pins differ from the first-hand one's | `mismatch`, whatever the policy would choose |
| Two directories introducing different pins | `ambiguous` until the user chooses |
| Two directories introducing the same pins | One record |

`lib/pledge/testdata/v1/mobile-peer-cases.json` holds these cases.

## Why the records are not signed

The mobile peers ADR described these records as signed. They are not, and v1 adds no signature
field to `MobilePeerBinding`. The validator rejects unknown fields, and nothing would check a
signature.

- **The channel already proves the introduction.** The consumer reached the directory over an
  authenticated transport, so it already knows which directory sent the records. A directory
  signature would prove only that, a second time.
- **A record's identity rests on its pins, and the transport checks them.** A binding claims an
  identity and carries the means to authenticate it:
  - an APK signing certificate, which Binder enforces;
  - an HTTPS domain and a P-256 key, which the handoff proves;
  - a P-256 key and a loopback endpoint, which the paired-session handshake proves;
  - an App Group, which the OS entitlement and `getpeereid` enforce;
  - a Wasm package, which its digest and host trust identify.

  First contact holds the peer to those pins, and then to `descriptorDigest`.

What a lying directory can still do is introduce a real app that claims a name it has no right to:
`example.bank/svc` whose pins are the attacker's own signing certificate. A signature from the
directory would not catch that. Only a signature by the named party would, and on four of the five
transports the pins already are the named party's key or certificate. So the defence lies in steps
4 and 6. An introduced record never overrides a first-hand binding for the same identity. Review
shows what the transport verified (the package and certificate digest, the verified domain, the
key fingerprint, the App Group, the package digest) beside the claimed identity, so the user
approves the pins and not the name.

Records that travel without an authenticated channel, such as a cached file or a relay through a
third app, would need the named party's signature. That is a v2 question, raised when a consumer
needs it.

## Not in v1

- **Where a consumer keeps what it was told, and what the user approved.** The SDKs check an answer
  and keep nothing. The app records the introductions (in `AppGroupLedger` or the `ext.peer`
  namespace of `lib/ledger`) and its own approval state, and drops a revoked directory's unapproved
  introductions by their `introducedBy` (step 7).

- **Publishing to a directory.** How a directory learns its records is up to the directory: its
  user adds them, or peers register through a contract or interface of its own. Desktop
  `peer_publish` has no mobile counterpart here.
- **Paging, watching for changes and remote directories.** A directory is a peer on the device,
  reached over one of the five transports.
- **Privacy of the question.** The directory sees which consumer asked (the transport
  authenticated it) and what the filter named. A consumer that would rather not reveal what it is
  looking for asks with no filter and filters locally, at the cost of `truncated` coming sooner.
