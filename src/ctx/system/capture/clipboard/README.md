# clipboard

`github.com/webong/ext/src/ctx/system/capture/clipboard` is the reusable, transport-free
system clipboard package inside the `src/ctx/system` package subtree (in module `src/ctx`).
It defines bounded multi-format snapshots, opaque generations, and conditional write and clear
operations. The embedding application supplies a policy and native backend.

Generation metadata can be queried without reading clipboard contents, so an application can
grant write-only access while retaining stale-write protection.

The library does not define grants, approval UI, remote request routing, implicit restoration, or
permission onboarding. A native mutation receipt reports dispatch separately from later
verification because operating-system clipboard APIs do not provide a cross-process transaction.

The native Apple, Android and .NET implementations live in
`act/clipboard` of [`pkg/ext-darwin`](../../../../../pkg/ext-darwin/act/clipboard), [`pkg/ext-android`](../../../../../pkg/ext-android/act/clipboard/README.md) and [`pkg/ext-windows`](../../../../../pkg/ext-windows/act/clipboard/README.md).
This Go package retains the portable contract. CTX invokes the installed
`system.clipboard.windows` Ext resource guest on Windows and
`system.clipboard.macos` on macOS. The native clipboard calls remain in the
Windows .NET and Apple Swift libraries. CTX selects the platform package and
applies its Ext package verification and trust policy; it does not implement
native clipboard calls in Go.
