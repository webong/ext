# Selected video

`ext-web/video` adds operations to the [selected document peer](SELECTED_TAB.md)
in the `ext.web.selected/v1` contract. Add one operation set per document grant
from the isolated receiver. Include the reviewed names in both the extension's
peer descriptor and the local tab selection.

```js
import { createSelectedDocument } from 'ext-web/selected';
import { createSelectedVideoOperations } from 'ext-web/video';

createSelectedDocument({
  runtime: (globalThis.browser ?? globalThis.chrome).runtime,
  document,
  createOperations: () => createSelectedVideoOperations({ document, navigator }),
});
```

`video.bind` takes the document `handle` and an `elementId` that resolves to an
existing top-document `HTMLVideoElement`. It returns an opaque `video` handle,
`expiresAt` in Unix milliseconds, the supported `observations` and a
`fullscreen` flag. The binding keeps the original DOM element. Replacing the
element with a video with the same ID ends the old binding. Each grant holds
one video at a time. The video expires after two minutes or is released
earlier by end, stall, detach, a media reset or error, or document revocation.

| Operation | Input | Result |
| --- | --- | --- |
| `video.bind` | `{handle, elementId}` | Video handle and supported observations |
| `video.observe` | `{handle, video}` | Video time, duration, dimensions, paused state, playback rate and ready state |
| `video.fullscreen.arm` | `{handle, video}` | Current fullscreen state and a temporary control inside the selected document |
| `video.fullscreen.status` | `{handle, video}` | Current state, observed entry and exit, and playback restoration status |
| `video.release` | `{handle, video}` | An empty object after cleanup |

Observations are pulled at most four times per second per document grant.
`busy` asks the caller to wait. Non-finite time and rate values are reported
as `null`. When the video offers frame callbacks, `frame-timing` adds the
latest available media timestamp and presented frame count. This contract
delivers scalar metadata.

Fullscreen operations appear when the document exposes the Fullscreen API
and its policy allows fullscreen. Arming displays **Enter video fullscreen**
for fifteen seconds. A trusted click or keyboard activation of that button
runs the browser's fullscreen request immediately in the document. A
script-generated click leaves the request armed. The peer reports entry and
exit only after the browser emits a matching fullscreen change. When the
video leaves fullscreen, the extension restores the paused state and
playback rate recorded at entry. The `playback` field reports `pending`,
`restored`, or `failed` if the browser rejects that restoration.

The [browser acceptance example](../../examples/web/selected-browser-peer)
checks synthetic and trusted activation, entry and exit, playback
restoration, the control tab, and stale handles after replacement and
navigation.
