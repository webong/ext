# Desktops v1

[cases.json](cases.json) is `ext.system.desktop/v1` (see
[the desktop ADR](../../../../../docs/adr-agent-desktop.md)): the bounds, the vocabulary, and request
and response cases for its six operations, `create`, `describe`, `launch`, `windows`, `wait` and
`destroy`. `operation_errors` gives, for each code an operation can fail with, one situation that
produces it, for a provider's live tests to reproduce.

A provider also serves `ext.system.surface.session/v1` for the windows of the desktops it created,
unchanged (`../../surface/v1`), and `ext.system.media/v1` with each desktop as a video endpoint whose
id is the desktop's handle (the `desktop` section of `../../media/v1/session.json`).

The Go binding is `src/ctx/system/device/desktop`.
