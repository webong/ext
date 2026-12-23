# One public `ext` command with product packages

Status: implemented in the source, release builder and installers. No release has
been published from this change yet.

`ext` is the main installer and combined entry point. CTX, CTN and CTO are programs
under `src/`: each module root is `package main` and builds one executable (`ctx`,
`ctn`, `cto`) that is its own command line and, when ext starts it as an installed
package, the `ext.command/v1` guest. They export no Go library API
([products as programs](adr-products-as-programs.md)). A product does not import
another product, and `ext` does not link them into its binary.

## Dispatch

`ext ctx`, `ext ctn`, `ext cto` and `ext sandbox` resolve through the same package
registry as any other command. Each package declares its commands in the
`ext.command/v1` manifest metadata, serves `ext.command.run` and is verified
before launch. `ext commands` and `ext which` show the package source and version.
The product binaries are the package artifacts ext installs, and they also run on their own.

The first-party package directories ship beside `bin/ext` under
`bin/ext-packages/`. They are part of the same release trust boundary as `ext`;
external packages installed under `EXT_HOME/packages` still need explicit
`ext package trust` approval tied to their content digest. A package from a
different source cannot silently replace a first-party command with the same
name.

Commands that need normal standard streams declare `transport: "socket"`.
Ext starts their guest with inherited stdin and connected stdout/stderr, and
carries plugin frames on a local loopback connection authenticated by a random
per-launch token. This preserves CTX's piped input and CTN's command output.
The ordinary JSON-line stdio package transport remains available to other
packages. Descriptor flags in the trusted declaration permit explicit numeric
file descriptors to reach a product that needs them, such as CTO's launch and
status descriptors. Ext's host dispatch lives in `bin/cmd`;
each product owns its guest entry in `src/<product>/internal/entry`.

The plugin engine has reverse calls and a route registry for guest-to-guest
communication. Product-to-product calls use declared plugin capabilities and
routes through Ext; one product must not import or launch another by name.
A command guest that declares a reverse call and a matching `requires` entry
runs inside `lib/pledge`'s execution graph. Before startup, the Go host reviews
the complete reachable closure under the package writer lock. C snapshots the
reviewed bytes, starts providers before consumers, and routes nested calls only
to those pinned providers. The writer lock is released before command execution;
replacement or revocation applies to subsequent invocations, not to bytes already
reviewed and running. Bundled commands use their bundled store and release trust
boundary. CTN's `ext.sandbox.admission/v1` calls to CTO use this same graph.

The graph's `command` launch keeps the existing authenticated loopback handshake
and inherits explicitly supplied standard handles. POSIX descriptor flags retain
their original numbers; Windows continues to reject numeric extra descriptors.
C owns spawning, transport authentication, cancellation, child reaping and graph
snapshot deletion. POSIX command processes have their own process groups;
Windows command processes remain in kill-on-close Job Objects. On close, consumers
stop before providers and snapshots are removed last. Go keeps command selection,
review policy, signal notification, terminal output and exit-code presentation.
Progress-based commands also run on the graph; their tagged progress is delivered
before the call returns. This replaces the Go socket launcher, recursive provider
launcher and separate single-package snapshot lifecycle.

`TestCommandGraphCLI` executes the real Go CLI against installed sealed fixture
packages. `scripts/package-acceptance.sh` requires its binary-pipeline, nested-call,
exit-code, deadline and revoked-provider cases, plus POSIX SIGPIPE, interrupt and
inherited-descriptor cases. Cleanup checks cover snapshots and, on POSIX, root and
provider processes. A C++ host is not part of this migration.

## Releases

`ext-vX.Y.Z` builds the public `ext` binary and the three verified package
artifacts for each supported platform. The archive has one public executable.
CTX, CTN and CTO keep their own Go module APIs and version labels inside their
package manifests. Publish module path tags for the product libraries and their
new dependencies before external `go get`; those tags are independent of the
`ext-v*` binary tag. New standalone `ctx-v*` and `ctn-v*` binary releases stop.

## Packages without commands

`ext package` installs, upgrades, trusts, lists and removes valid plugin packages
whether or not they expose `ext.command/v1`. Trust approves the verified package
digest for this host; it does not create commands or grant authority in adapter
or other consumer scopes. Invalid command metadata is reported separately and
never registered, while the package can still be managed for its other contracts.
The shared store is `EXT_HOME/packages`, with scoped trust in its hidden
`.package-trust.json` ledger. Old command and adapter stores and their trust
files are no longer imported. Reinstall reviewed packages into the current store
and approve them explicitly. Adapter and command approvals remain separate.


Native library preparation is exposed directly as `ext bundle fetch` and
`ext bundle bind`, which a Go project runs from `go generate` with the installed `ext`. There is no
intermediate `lib` subcommand or compatibility alias for the old top-level name.
See [the package command model](adr-cli-package-model.md).
