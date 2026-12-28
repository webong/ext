# system/credential

`github.com/webong/ext/src/ctx/system/service/credential` holds the portable credential
integration inside the `src/ctx/system` package subtree (in module `src/ctx`). It depends only on the Go standard
library, so a host can consume it without a native store implementation.

| Package | Contents |
| --- | --- |
| `adapterkit` | Serves credential operations against a supplied `Store` |
| `client` | Client for CTX's credential process protocol |

An adapter executable parses its process envelope and passes an `Invocation` to
`adapterkit.Run`. The store itself is supplied by the adapter that owns the
native mechanism, such as `xallet.app/tip/keychain`, `xallet.app/tip/credman`, or
`xallet.app/tip/secret_service`.

`client` talks to CTX's credential process protocol and has no dependency on a
native store; using it requires a CTX host.

See [native credentials](../../../../../docs/credentials.md) and the
[adapter API](../../../../../docs/adapter-api.md).
