# Apple clipboard binding

`ExtClipboard` supplies portable clipboard values and a `@MainActor`
`SystemClipboard` implementation over `NSPasteboard` on macOS and `UIPasteboard`
on iOS. The caller fixes allowed formats and byte bounds before access.

On macOS, `SystemClipboard` binds an explicit `NSPasteboard` resource and
defaults to `.general`. Its generation combines the stable pasteboard name with
the OS change count, so an Ext host can obtain a generation in one process
session and use it for a conditional write in another. Formats are exact
pasteboard type names; the binding does not convert them. UTF-8 plain text uses
`public.utf8-plain-text`.

Native clipboard APIs do not provide an atomic cross-process compare-and-swap.
The implementation checks its opaque generation immediately before mutation
and returns a dispatch receipt; callers that need verification perform another read.
`currentGeneration()` does not read content and remains available under a write-only policy.

The macOS SDK release also carries the sealed `system.clipboard.macos` Ext
resource guest. Install it as an Ext package and authorize its `read` and
`write` operations independently. The guest uses the host-selected pasteboard,
format list and byte ceiling, and keeps clipboard values out of diagnostics.
Set `EXT_CLIPBOARD_PASTEBOARD` in the guest launch environment to `general` or
an existing pasteboard name. The fixture uses `private` to create a temporary
named pasteboard and reads its actual name from `status`.
`scripts/clipboard-macos.sh` builds the guest and runs the product-agnostic
Ext host fixture against separate target and control pasteboards.
