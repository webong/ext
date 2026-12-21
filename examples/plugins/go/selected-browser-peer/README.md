# Selected browser peer

This example bridges a reviewed browser extension to the Ext live peer
directory. It supplies two modes in one binary. `serve` runs as the
browser's Native Messaging application. `call` opens the live peer as a
separate Ext host and selects the configured provider identity and revision.

Build `lib/pledge` and `lib/ledger` using the same shared-library builds
used for [Ext live peer acceptance](../../../../docs/live-peer-native-interface.md).
From the repository root, build the example with:

```sh
go build -o /absolute/path/selected-browser-peer ./examples/plugins/go/selected-browser-peer
```

Use owner-private absolute paths for the ledger and credential. For example,
create the credential file with permission mode 0600 using Node:

```sh
node --input-type=module -e '
  import { randomBytes } from "node:crypto";
  import { writeFileSync } from "node:fs";
  writeFileSync(process.argv[1], randomBytes(32).toString("base64url") + "\n", { mode: 0o600, flag: "wx" });
' /absolute/path/credential
```

The browser adapter's Native Messaging manifest should allow only the
reviewed extension, with a launcher that runs:

```sh
export EXT_PLEDGE_LIBRARY=/absolute/path/to/libext_pledge_host.dylib
exec /absolute/path/selected-browser-peer serve \
  --ledger-library /absolute/path/to/libext_ledger.dylib \
  --ledger /absolute/path/browser-ledger.json \
  --credential-file /absolute/path/credential
```

Use the library filenames built for the target system. The C peer runtime
handles endpoint ownership, verified descriptors, requests, deadlines and the
publication lease. The example accepts a file containing 32 random bytes
encoded as unpadded base64url. It reads the credential again during review,
authorization and renewal. Removing the credential stops authorized calls
and ends publication on renewal.

Start the browser connection using the `ext-web/selected-native` example in
the [selected document guide](../../../../pkg/ext-web/SELECTED_TAB.md). Pass
the same ledger, provider defaults and credential to the call mode:

```sh
printf '%s\n' '{"handle":"paste-the-selected-handle"}' |
  EXT_PLEDGE_LIBRARY=/absolute/path/to/libext_pledge_host.dylib \
  /absolute/path/selected-browser-peer call \
  --ledger-library /absolute/path/to/libext_ledger.dylib \
  --ledger /absolute/path/browser-ledger.json \
  --credential-file /absolute/path/credential \
  --operation document.describe
```

Supply `--id` and `--revision` to both modes when the deployment uses a
reviewed identity other than the example's `example/selected-browser` and
`fixture-1`. Run `capabilities` with empty input to verify the connection
before creating a selection.
