# Native audio sessions

`ext.system.audio/v1` exposes a selected local PCM source or sink to an
authorized Ext host. The [Go wire types](../src/ctx/system/capture/audio/session.go)
and [shared fixtures](../tests/fixtures/system/audio/v1/session.json) are
available to hosts that want typed payloads.

| Provider | Capture | Playback |
| --- | --- | --- |
| `system.audio.macos` | The observed default microphone and system audio on an observed display, macOS 13 or later. Screen Recording and microphone access use their respective macOS settings. | The observed default output device, macOS 12 or later. |
| `system.audio.windows` | Active WASAPI input endpoints and loopback on active render endpoints. Windows privacy and device policy apply. | Active WASAPI render endpoints. |

The macOS and Windows release builders seal version `1.0.0` of each resource
as `system.audio.macos.zip` or `system.audio.windows.zip`, respectively. The
assets are produced by the next corresponding `ext-macos-v*` or
`ext-windows-v*` release built from this source. The Windows release currently
targets x64. Local builds can seal and install the manifests in
[the macOS guest](../pkg/ext-darwin/act/capture/audio/Guest) and
[the Windows guest](../pkg/ext-windows/act/capture/audio/Guest).

Open the installed package once through the Ext process host with descriptor
and artifact verification. Keep that process session for discovery, opening and
all subsequent transfers. The host authorizes the declared operation and answers
the reverse action `ext.system.audio.grant/v1` / `authorize`. That action
receives `{"endpoint_id":"…","direction":"capture"}` and returns
`{"allowed":true}` only for the approved endpoint and direction. An absent,
false, failed, or timed-out answer denies access. The guest rechecks the grant
before each transfer, and closes the affected stream when the host declines it.
Closing the process session revokes every open stream immediately.

An embedded Swift app can use the `ExtAudioPeer` SDK product and create an
`AudioPeer` for one authenticated connection. The app supplies per-call review
and distinct endpoint grants, retains the peer owner, and calls `close()` on
revocation or disconnect. A macOS app can publish the service with
`ExtPluginPeer.PeerHost.publish`. The canonical C peer runtime verifies the
descriptor and manages publication. Its individual calls do not create a
persistent audio connection, so clients that disappear without `stop` are
detected by the audio session's idle deadline.

## Operations

| Operation | Request | Result |
| --- | --- | --- |
| `list` | `{}` | `{"endpoints":[{"id":"…","name":"…","direction":"capture"}]}` with at most 64 endpoints. |
| `open_capture` or `open_playback` | `{"endpoint_id":"…","max_packet_bytes":3840,"max_duration_ms":5000}` | An opaque `session_id`, the selected limits, and `format: {"encoding":"pcm_s16le","sample_rate":48000,"channels":2}`. |
| `read` | `{"session_id":"…"}` | `{"pcm_base64":"…"}` for one packet, or `{"pcm_base64":null}` when no samples are ready. |
| `write` | `{"session_id":"…","pcm_base64":"…"}` | `{}` after accepting one packet. |
| `stop` | `{"session_id":"…"}` | `{}` after closing the source or sink. |

Each session takes one explicit endpoint and one direction. Use interleaved
signed little-endian stereo PCM16 at 48 kHz. Packet ceilings are a multiple of four
from 4 to 3,840 decoded bytes. The caller selects a duration from 1 to 300,000 ms.
A session also expires after 2,000 ms without successful transfers. The host can
have one capture and one playback session on the connection. Capture queues
discard old samples when their bounds are reached. Playback reports `busy`
when the output queue is full. Stop clears pending data. A stale session returns
`not_found`, an unapproved endpoint or a capture consent refusal returns
`denied`, and malformed audio or excess bytes returns `invalid` or `too_large`.

[scripts/audio-macos.sh](../scripts/audio-macos.sh) builds and seals the resource
and opens it through Ext. Set `EXT_AUDIO_REQUIRE_PLAYBACK=1` on a desktop with an
output endpoint. Set `EXT_AUDIO_TEST_CAPTURE=tone` in a desktop session that
already has screen-capture consent to exercise controlled 1 kHz loopback.
`EXT_AUDIO_TEST_CAPTURE=denied` checks a capture endpoint on a host where that
permission is withheld.
