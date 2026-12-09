# Apple system library

`ExtSystem` observes display geometry, visible windows, native UI structure, and
permission state. On macOS it uses Core Graphics and the Accessibility API to
observe the local desktop and the focused or explicitly selected application. On iOS it reports only the
screens, windows, and views visible to the calling application. Accessibility
text is opt-in.

The same target also provides bounded PCM playback on Apple platforms. On iOS,
it exposes ReplayKit app capture and a Broadcast Upload Extension base class;
the application supplies the sink and owns the capture consent flow. On macOS
it provides ScreenCaptureKit display capture, microphone and system-audio
capture, window screenshots, pointer input addressed to a revalidated opaque
`WindowInfo`, Accessibility actions against revalidated
elements, and typed Apple Event dispatch. The caller chooses targets and event
mappings and owns grants, permission prompting, encoding, transport and policy.
`ExtSystem` also provides mobile extension helpers: `ShareExtensionLoader`
normalizes `NSExtensionItem` text, links, and file attachments through a
caller-supplied `ShareAttachmentSink` (or an `AppGroupAttachmentSink` with an
explicit app-group identifier), and `KeyboardEditor` bounds selection, context,
insertion, deletion, editor submission, and keyboard switching. It ships no
extension registry, capability inbox, projected action, app launch, or
application identity.

`ExtSystem` does not open settings, present approval UI, or provide remote
access.

`SystemSurfaceController.windows(pid:limit:)` discovers on-screen windows for a
selected process. `currentWindow(_:)` refreshes the same window's geometry. Input
checks the window's identity and original geometry. Click, drag, and scroll
use the selected window. Standalone moves return `.unsupported` because AppKit
can deliver one posted mouse move to multiple windows in the process.
A focus change after a key
has been posted can deliver it to another window's responder while the event
still carries the selected window's number. The controller returns `.unsupported`
for keyboard requests.

## Scoped macOS Accessibility

Pass the selected application's PID and process generation to
`SystemAccessibilityObserver.observe(scope:)`. Use `AccessibilityScope.application(pid:)`
to capture a generation during target selection, or use the identity carried by
a `WindowInfo` from `SystemSurfaceObserver` to restrict the walk to that window.

```swift
let scope = AccessibilityScope(pid: window.pid, processStartID: window.processStartID, window: window)
let options = try AccessibilityOptions(includeText: true)
let observation = try SystemAccessibilityObserver(options: options).observe(scope: scope)
if let field = observation.elements.first(where: { $0.attributes["AXIdentifier"] == .string("name") }) {
    let value = try observation.read(element: field.handle, attribute: "AXValue")
}
```

The observation reports typed attributes, actions and writable attribute names
with a `complete` or `partial` status. `includeText` adds text-bearing attributes
such as `AXTitle` and `AXValue`. Readback can request additional plain-data
attributes by name. The observation retains native references for `read`, `set`
and `perform`. Each operation revalidates the process generation and current
tree membership. A handle from another observation throws `.outOfScope`, and a
closed window or detached element throws `.staleReference`.

Window scopes use the native `_AXUIElementGetWindow` bridge to match the exact
Core Graphics window ID, including when two windows share a frame. This macOS
symbol is undocumented and resolved at runtime. Use
`SystemAccessibilityObserver.supportsWindowScope` to check bridge availability
before attachment. Window scope throws `.unsupported` if the symbol is unavailable.

Run `scripts/surface-click-darwin.sh --accessibility` in a logged-in macOS session
with Accessibility access to exercise the two-app fixture.
