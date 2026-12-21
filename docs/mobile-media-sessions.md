# Mobile media sessions

An app publishes `ext.system.media/v1` through its existing authenticated Ext
connection. The app collects system consent, chooses the capture source and
permitted sample kinds, and closes the capability when its connection or app
lifecycle ends. The Ext guest validates framed calls against its descriptor
before dispatch. The app reviews each operation independently of native consent.

| SDK | Media capture | Audio playback |
| --- | --- | --- |
| iOS Swift SDK | `ExtMediaPeer` exposes ReplayKit in-app capture and a ReplayKit Broadcast Upload Extension. The approved source determines whether video, app audio or microphone samples are delivered. | `ExtAudioPeer` with the SDK's `ExtAudio`. The app sets its AVAudioSession and approves the output grant separately. |
| Android AAR | `io.github.webong.ext.system.android.SystemMediaGuest` exposes authorized MediaProjection video and optional capturable app audio on Android 10 or later. The app owns the projection intent result and foreground service. | The same guest can advertise independent `ext.system.audio/v1` playback through the Android audio track. |

These capabilities ship with the respective SDK builds from this source. The
app and any upload extension are installed under app ownership. The app
supplies its authenticated connection, lifecycle hooks and grants.

## Capture wire

| Operation | Request | Result |
| --- | --- | --- |
| `endpoints` | `{}` | `endpoints` (each has `id`, `name`, `kinds`, `formats`), `maxSampleBytes`, `maxDurationMs`, and `idleTimeoutMs` |
| `open` | `{"endpoint":"…","kinds":["video"],"durationMs":10000}` | `{"session":"…"}` |
| `read` | `{"session":"…"}` | `{}` while pending, then `{"sample":{…}}` for one sample |
| `stop` | `{"session":"…"}` | `{}` |

Publish only locally approved capture sources. A capture approval is scoped to
the supplied source and kinds. It is consumed once, including when a capture
session ends through a timeout or native stop. To start again, the app supplies
a new approval and follows the platform's consent requirements.

Use one capture session per connection. The caller may request up to 300,000 ms
with a 2,000 ms idle deadline. Delivery keeps the latest complete sample per
selected kind. Each decoded sample is bounded to 262,144 bytes. Fields include
`kind` (`video`, `appAudio`, or `microphone`), `format`, a positive increasing
`sequence`, a session-relative `timestampUs`, and base64 `bytes`. A `jpeg`
is an independent image with `width` and `height`. An audio sample declares
`sampleRate` and `channels` with complete little-endian interleaved frames of
`pcm-s16le` or `pcm-f32le` as advertised. Stop, native session end, or local
revocation discards all queued data and closes the native capture. Capture
polling and playback writes use separate grants and session IDs.

See [the mobile wire fixtures](../tests/fixtures/system/media/v1/session.json)
and [the audio session contract](native-audio-sessions.md).
