# src/ctn/contract/inference — portable inference resource

`src/ctn/contract/inference` is the provider-neutral, transport-free inference layer used by
CTN and available to Cymonkey and future applications. It sits above `src/ctn/contract/model` (low-level local
model support) and below provider adapters (OpenAI, Anthropic, Gemini, Ollama,
OpenAI-compatible, ONNX Runtime, etc.).

```
src/ctn/contract/model
   │
   ▼
src/ctn/contract/inference
   │
   ├── public transport-free contracts
   ├── local src/ctn/contract/model adaptation
   └── HTTP/client primitives where appropriate
   │
   ▼
plugin integration and provider adapters
   │
   ├── CTN
   └── future consumers, including Cymonkey
```

## Contract

The language-neutral contract is `ext.intelligence.inference/v1`, recorded in
[docs/contract-names.md](../../../../docs/contract-names.md). It is served through the
Ext plugin contract (`ext.io.pc/v1`) using the existing plugin host/guest
mechanics (`pkg/ext-go/engine`). A separate integration package,
`src/ctn/inference`, bridges `src/ctn/contract/inference` and the plugin engine so the
core never imports CTX, CTN, Cymonkey, or a concrete provider.
See [provider packaging and discovery](../../../../docs/inference-providers.md) for the
build, install, trust, and CTN flow.

## Capabilities

The `Provider` interface is split into small capability interfaces. A provider
implements only what it supports and advertises it in `ProviderInfo`:

- `Provider` — `Info`, `Close`
- `Generator` — `Generate`
- `Streamer` — `Stream` (through `EventSink`)
- `Embedder` — `Embed`
- `Transcriber` — `Transcribe`
- `Synthesizer` — `Synthesize`
- `ModelLister` — `ListModels` (optional)

## Operations

- generation (`Generate`, `Stream`)
- embeddings (`Embed`)
- transcription (`Transcribe`)
- speech synthesis (`Synthesize`)
- capabilities and health (`Info`)
- structured output (`OutputSchema` JSON Schema)
- tool-call proposals (`ToolDefinition` → `ToolCall`)
- multimodal inputs (text, image, audio, video, file)

## Errors

Stable, typed failures inspected with `errors.Is`:

`ErrAuthentication`, `ErrAuthorization`, `ErrRateLimit`, `ErrTimeout`,
`ErrCanceled`, `ErrUnavailable`, `ErrUnsupported`, `ErrInvalidRequest`,
`ErrInvalidResponse`, `ErrResourceExhausted`, `ErrIncompatibleModel`,
`ErrTransientNative`.

`RemoteError` carries a code, bounded message, optional retry-after delay, and
originating provider. Credentials and remote response bodies never appear in
errors.

## Module

- Module path: `github.com/webong/ext/src/ctn`; package path: `github.com/webong/ext/src/ctn/contract/inference`
- Go: 1.26.0
- No external dependencies in the `src/ctn/contract/inference` package (standard library only; the `src/ctn` module itself has dependencies)

## Platform matrix

| Platform | Native backend | Provider guest and status |
|----------|----------------|---------------------------|
| Apple | CoreML (`pkg/ext-darwin/int/model`) | `.mlmodel` float32 multi-array backend; provider guest lives in `xallet.app/tab/coreml` (Ext's CI never fetches adapters) |
| Windows | ONNX Runtime CPU (`pkg/ext-windows/int/model`) | optional .NET backend; provider guest lives in `xallet.app/tab/onnxruntime` (Ext's CI never fetches adapters) |
| Android | TensorFlow Lite (`pkg/ext-android/int/model`) | optional float32 backend and `ModelTensorGuest` binding; host supplies the runtime; NNAPI remains a stub |
| Linux | ONNX Runtime CPU (`pkg/ext-windows/int/model`) | shares the optional .NET backend; provider guest lives in `xallet.app/tab/onnxruntime` (Ext's CI never fetches adapters) |

No provider is documented as implemented unless it performs real inference.
Tools are proposed, never executed automatically.
