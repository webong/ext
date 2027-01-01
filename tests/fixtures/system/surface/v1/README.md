# surface v1

`cases.json` covers the observation of the local desktop in its wire form, the JSON every binding
exchanges: a surface snapshot (displays and windows), a permission snapshot and an accessibility
snapshot, and the options that bound them. A case gives one snapshot object and whether it is valid; a
binding decodes it into its own model and validates it, and a snapshot that does not decode (a field of
the wrong type) is invalid too. Timestamps are RFC 3339.

**Surface snapshot** (`platform`, `coordinate_space`, `observed_at`, `displays`, `windows`,
`display_status`, `window_status`):

- `platform`, `coordinate_space` and `observed_at` are set.
- A display has an id, `bounds`, an optional `scale` (left out when unknown, never negative) and
  `primary`; display ids are unique and at most one display is primary.
- A window has an id, a `pid` of at least 1, `process_start_id` (which may be empty, where the OS
  exposes no process generation), `bounds` and `on_screen`; window ids are unique.
- Bounds have a positive width and height; coordinates may be negative.
- Each status follows `capability/v1`.

**Permission snapshot** (`platform`, `observed_at`, `accessibility`, `screen_recording`): a state is
`ready`, `denied`, `not-determined`, `not-required`, `unsupported` or `unavailable`, with an optional
`scope`. `ready`, `denied`, `not-determined` and `not-required` take no reason; `unsupported` takes
`unsupported` or `tool_missing`; `unavailable` takes none, `permission`, `no_device` or `tool_missing`.

**Accessibility snapshot** (`platform`, `observed_at`, `status`, `elements`): element ids are set and
unique; a `pid` is at least 1; a role is set; `process_start_id` may be empty; bounds are positive;
action names are not empty and `actions` may be left out; a `parent_id` (left out for a root) names
another element of the snapshot, and the parents have no cycle. A parent may come after its child.

**Options**: surface `maxDisplays` and `maxWindows` are 1 to 65,536 (defaults 64 and 4096);
accessibility `maxElements` is 1 to 65,536 and `maxDepth` 1 to 256 (defaults 1024 and 16). A zero is
`invalid` in every binding (Go `SurfaceOptions.Validate` and `AccessibilityOptions.Validate`). The defaults
come from the default constructor: Swift's and Java's, and Go's `DefaultSurfaceOptions` and
`DefaultAccessibilityOptions`. A timeout is positive in Go and Java; it is not a case.

Not covered, because it is each platform's own observation: which displays and windows exist, the
coordinate space a platform chooses, the accessibility tree a platform walks, and native input and
capture (the surface controller, pointer and media capture).

`session.json` covers the request and response wire rules for the separate
[`ext.system.surface.session/v1` contract](../../../../../src/ctx/system/capture/surface/session.md).
The session cases exercise handle syntax, wire bounds, capture geometry, feature profiles
(including Darwin's user-desktop `keyboard: unsupported` with click/drag/scroll pointer kinds, and
all six kinds on Windows), `activate`, which a guest declares only if it can do it, window titles,
which `discover` gives only on request,
the scoped Accessibility result, and stable errors for stateful operations. Go, Swift and C#
run it. Live tests supply the actual native windows, focus and element replacements.

`control.json` covers the stateless `ext.system.surface/v1` control contract: the top-level
`capture` and `input` requests target a nonexistent window that guests must reject, `requests`
exercises valid and invalid wire bounds for both operations, and `darwin_unsupported` records
the input kinds (`pointer-move`, `keyboard-text`, `keyboard-key`) that Darwin's user-desktop
controller refuses with `unsupported`. `lib/pledge` runs the requests too.

`desktop.json` covers `ext.system.surface.desktop/v1` (see
[the desktop ADR](../../../../../docs/adr-agent-desktop.md)): the bounds, the vocabulary, and request
and response cases for its eight operations, `create`, `attach`, `describe`, `launch`, `windows`,
`wait`, `detach` and `destroy`. A provider declares and serves `create` and `destroy`, or `attach` and
`detach`. `operation_errors` gives, for each code an operation can fail with, one situation that
produces it, for a provider's live tests to reproduce. A provider also serves
`ext.system.surface.session/v1` for the windows of the desktops it created, unchanged, and
`ext.system.media/v1` with each desktop as a video endpoint whose id is the desktop's handle (the
`desktop` section of `../../media/v1/session.json`). The Go binding is `src/ctx/system/device/desktop`.
