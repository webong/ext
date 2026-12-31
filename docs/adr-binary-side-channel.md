# ADR: a binary side channel for bulk bytes

Status: proposed, not decided. Nothing here is implemented. Measure the cost first
(see [Before deciding](#before-deciding)).

## Problem

`ext.io.pc/v1` frames are JSON, and JSON stays the wire format for control: the
fixtures and schemas in `tests/fixtures` are the contract, the pure-language guest
SDKs need nothing beyond their standard library, and everything that is hashed
(manifests, the store, trust records, sealing) is JSON already.

Bulk bytes fit JSON badly. Today they travel as base64 inside the payload:

| Contract | Field | Bound |
| --- | --- | --- |
| `ext.intelligence.tensor/v1` (`src/ctn/model`) | tensor data | 16 MiB of raw tensor data each way |
| audio capture (`src/ctx/system/capture/audio`) | `pcm_base64` | the frame limit |
| surface capture (`src/ctx/system/capture/surface`) | image `data` | sized to leave room for base64 under 24 MiB |

Base64 adds a third to the size, and the bytes are copied several times on the way:
raw bytes, base64 text, the JSON frame, the parse, then decoded bytes again. The
24 MiB frame limit (`EXT_PLEDGE_HOST_MAX_FRAME`, `EXT_PLEDGE_GUEST_MAX_FRAME_BYTES`)
therefore holds about 18 MiB of raw data. On the WebView route the cost is worse:
one 4 MB frame cost about 27 MB in the macOS content process and about 100 MB in
the Android renderer ([the Wasm ABI](wasm-abi.md#memory)).

What exists does not cover this case:

- **Data endpoints** ([reverse calls, progress and endpoints](adr-plugin-reverse-progress-endpoints.md#data-endpoints))
  carry continuous data over a loopback `ws`, `http` or `tcp` connection. They suit
  media and relays. For one bounded blob per call they cost a listener, a token and
  a connection, and an in-process guest (a C ABI library or a Wasm ABI module)
  or a WebView guest has no loopback listener to offer.
- **Engine streams** (`ext_pledge_stream.h`) emit JSON items, so they have the same
  problem.
- **Argv/stdio adapters** carry binary streams, but only as a compatibility binding
  outside the JSON handshake.

## Proposal

Keep the envelope JSON and carry bulk bytes beside it as **attachments**: ordered,
length-delimited byte ranges that belong to one frame. The payload refers to them
by index. The engine moves attachments as opaque bytes and never parses them.

### Data model

A payload value that would have been base64 becomes a reference:

```json
{"tensors": [{"shape": [1, 3, 224, 224], "format": "float32", "data": {"attachment": 0}}]}
```

- The reference is `{"attachment": <index>}`, where the index counts from 0 in the
  order of the frame's attachments.
- Each attachment is referenced exactly once. A frame with an unreferenced or
  doubly referenced attachment, or a reference to a missing index, is invalid.
- A contract's schema declares which fields may be attachments. The schema
  vocabulary gains one type for this, so every language's validator reads the same
  rule from `tests/fixtures`.
- Fixtures stay readable JSON: a fixture gives an attachment's bytes as base64 in a
  separate `attachments` array, never inline in the payload.

### On each transport

Each transport adds attachments its own way. The data model above is the same on
all of them.

| Transport | Carrying attachments |
| --- | --- |
| JSON lines (process, socket) | The envelope gains `"attachments": [len0, len1, …]`. Exactly that many raw bytes follow the newline, in order, with no separator. A reader that did not negotiate attachments never receives such a frame. |
| C ABI shared library | ABI version 2 adds a table of `(pointer, length)` pairs to the request. The host owns request attachments, as it owns request buffers today. Response attachments are the open question below. |
| Wasm ABI module | The same table, as offsets into linear memory: one copy in and one copy out, with no base64 and no JSON string. |
| WebView | Not designed yet. Strings cross the page boundary today. Candidates are a custom URL scheme handler (`WKURLSchemeHandler`) that the page reads with `fetch` as an `ArrayBuffer`, and ArrayBuffer web messages on Android. Neither has been tried. |
| HashiCorp gRPC | A repeated `bytes` field beside the `BytesValue` that carries the envelope. |

### Negotiation and fallback

- The handshake descriptor declares whether a side supports attachments. A frame
  carries attachments only when both sides declared support.
- **The engine falls back when one side lacks support.** It inlines each attachment
  as `{"attachment": i, "base64": "…"}` when it forwards to a guest without support,
  and accepts that form from one. Every SDK keeps working without attachments, and
  a contract defines one data model, not two.
- Fallback brings back the base64 cost and the frame limit, so a host can refuse
  fallback for a contract whose payloads would not fit.

### Limits and admission

- Attachments have limits separate from the frame limit: a maximum count, a maximum
  size for each and a maximum total per frame. The host sets them, and a contract
  may state its own lower bounds, as `ext.intelligence.tensor/v1` already states 16 MiB.
- Lengths come before the bytes on every transport, so the engine admits or refuses
  a frame before it allocates or reads any attachment. An over-limit frame is
  refused with the existing `too_large` code.
- Attachments are payload, so they are never logged or put in an error, as payloads
  are not today.

### Scope

- First version: requests and responses only. Progress frames and reverse calls
  later, if a contract needs them.
- Continuous data stays on data endpoints or streams. Attachments are for bounded
  bytes that belong to one call.
- Zero-copy shared memory, mapping a buffer into the guest without copying it, is a
  later option for the C ABI and Wasm ABI paths. Attachments in this form do not rule
  it out.

### What it changes

- `lib/pledge` first: the wire parser and writer, admission, the limits and the
  fallback, with cases in `lib/pledge/testdata`. Then the C ABI version 2
  (`ext_pledge_guest.h`) and the Wasm ABI.
- Every binding and SDK in turn. Until an SDK adds support, the fallback serves it.
- The schema vocabulary and the validators gain the attachment type.
- Contracts move one at a time, each through a version bump or by accepting both
  forms: `ext.intelligence.tensor/v1`, audio PCM, then surface images.

## Open questions

1. **Response attachments over the C ABI and Wasm ABI.** Today the host owns
   every buffer and gives a fixed 24 MiB response buffer. Attachments of unknown
   size need either guest-allocated buffers that the host frees with
   `ext_pledge_guest_free`, which reverses today's ownership rule, or a second call
   that copies them out once their sizes are known.
2. **The WebView route.** Whether either candidate carries bytes without a copy into
   a JavaScript string, and what each costs on a device.
3. **Digests.** Whether an attachment may carry a SHA-256 so a receiver can check it,
   or whether the transport's own integrity is enough.
4. **Reference syntax.** `{"attachment": n}` could collide with a contract field of
   that name. The alternative is a reserved key such as `{"$attachment": n}`.

## Before deciding

Measure how much of a call's time and memory is base64 and JSON, on the real paths:

- `ext.intelligence.tensor/v1` through the Core ML and ONNX Runtime providers, at 1, 4 and
  16 MiB;
- audio capture at a realistic chunk rate;
- one surface capture image;
- the same payloads through the WebView route on an emulator and, if possible, a
  device.

If the encoding is a small share of the cost, keep base64 and do not build this.
