# macOS surface resource guest

`ExtSurfaceGuest` is a private Ext package executable. It binds the native
`ExtSurface` window controller in `pkg/ext-darwin/act/capture/surface` and uses
`ExtHostResources` to obtain the C ledger's process birth token. Every capture and input
call rechecks the selected window's ID, process generation, geometry, and (for
input) focus. Window capture requires macOS 14 or later; input uses the current
macOS accessibility permission.

It also serves `ext.system.surface.desktop/v1` for the desktop it runs on, through `ExtUserDesktop`:
`attach` names it, `windows` lists its windows, `wait` returns what happens to them, and `detach` lets
go. A window's record, without its `window` handle, is the `target` of `capture` and `input`. Listing
needs no permission, and a record holds no title. It starts and closes nothing, so it declares no
`create`, `launch` or `destroy`.

`scripts/surface-desktop-darwin.sh` follows a window of its own on the desktop it runs on. With `--input` it also takes the
focus and clicks, drags and scrolls in that window, for which the program that runs it needs Accessibility.

The `ext-macos` release builds and seals `system.surface.darwin.zip`. Install
and trust that package through `ext package` before CTX desktop commands use it.
