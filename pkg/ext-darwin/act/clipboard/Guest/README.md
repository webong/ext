# macOS clipboard resource guest

`system.clipboard.macos` exposes the `ext.system.clipboard/v1` capability
through the Ext JSON-line guest protocol and the `ExtClipboard` native
binding. It serves the selected macOS pasteboard; the default is
`NSPasteboard.general`. An Ext host may pass `EXT_CLIPBOARD_PASTEBOARD` in the
guest process environment to bind a named pasteboard. The value is host launch
configuration and is not accepted from the invocation payload. Use `private`
to create a unique temporary pasteboard; the `status` operation returns its
actual name so a host can reopen that resource in another guest process. Keep
the creating guest alive while the temporary pasteboard is in use.

The host authorizes `read` and `write` independently for every call and checks
its own allowed formats and byte ceiling. Calls carry explicit formats and a
byte ceiling; generations are stable across host process sessions for the
same pasteboard. The guest returns bounded clipboard data only in the call
result. Its stderr and Ext diagnostic events contain no clipboard payload.

The release build seals this executable as `system.clipboard.macos.zip` beside
the macOS SDK assets. Install it with `ext package install`, then review and
trust the installed package before a product invokes it. The guest supports
exact `NSPasteboard` type names, such as `public.utf8-plain-text`; it performs
no format conversion or permission prompting.
