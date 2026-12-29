# Media sessions v1

[session.json](session.json) gives the application-owned capture wire shape
for pending and populated reads. See [Mobile media sessions](../../../../../docs/mobile-media-sessions.md).

Its `desktop` section is a desktop of [`ext.system.desktop/v1`](../../desktop/v1) as an endpoint:
the endpoint's id is the desktop's handle, and its only kind and format are `video` and `jpeg`. The
desktop package's Go tests check it (`src/ctx/system/device/desktop`).
