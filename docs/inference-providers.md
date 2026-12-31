# Inference provider packages

`src/ctn/contract/inference` defines the portable provider contract. CTN's plugin
integration in `src/ctn/inference` serves a provider guest and packages its
executable. The package store in `pkg/ext-go/cengine/pledge/host/store` (the engine's) verifies sealed
packages, matches contracts, and selects the executable for the current
platform. The scoped trust ledger pins reviewed digests; `lib/pledge` owns its format, and Go reads and
writes it through the engine (`cengine/pledge.TrustStateOf`, `TrustRecord` and `TrustRevoke`,
which report a `cengine/pledge/trust.State`).
ext adapters, CTN inference providers, and Ext commands use separate scopes.

## Build, install, and trust

The Go guests in [xallet/tab](https://github.com/xallet/tab) are `xallet.app/tab/openai`, `xallet.app/tab/ollama`,
`xallet.app/tab/anthropic`, and `xallet.app/tab/gemini`. Build one for the machine where it
will run, then create and install a sealed package. From a checkout of
[xallet/tab](https://github.com/xallet/tab):

```sh
go build -o /tmp/ext-openai ./openai
ctn inference package openai 1.0.0 /tmp/ext-openai /tmp/openai-package
ctn inference install /tmp/openai-package
ctn inference providers
```

`package` refuses to replace an existing output directory. `install` refuses
to replace an installed package and prints its package digest. The default
store is `<EXT_HOME>/packages` (or the shared Ext config home); set
`EXT_INT_PACKAGE_ROOT` to use another store. The old inference-specific environment override is no longer read. Installation alone grants no
execution authority. After reviewing the package, record its exact digest:

```sh
ctn inference trust openai
export EXT_ADAPTER_VALUE_endpoint=https://api.openai.com/v1
export EXT_ADAPTER_VALUE_api_key=<provider-key>
ctn inference capabilities --provider openai
```

`ctn inference untrust openai` revokes the stored grant. Existing deployments
can still use `EXT_INFERENCE_TRUST_<ID>` with uppercase ID and `/`, `.`, and `-`
replaced by `_`; its value must equal the current package digest. CTN rechecks
the package, trust record, and executable digest immediately before launching
the guest. The provider endpoint is explicit;
none of the guests silently selects a remote service. Ollama accepts an empty
API key and an OpenAI-compatible endpoint such as
`http://127.0.0.1:11434/v1`. A changed package needs a newly reviewed digest.

The guest interfaces are portable. A non-Go guest can serve the same
`ext.intelligence.inference/v1` operations and Ext JSON-line process transport; the Go
package helper is only a convenience for Go-built executables. The package
manifest, not the implementation language, controls discovery.

## Current adapters

| Guest | Implemented operations |
| --- | --- |
| OpenAI-compatible, Ollama | generation, streaming, embeddings, model listing, tool proposals through chat completions |
| Anthropic | generation, inline images, tool proposals and results, JSON Schema output through Messages |
| Gemini | generation, inline images, function proposals and results, JSON Schema output through `generateContent` |

Unsupported operations and media types return a typed `ErrUnsupported`
response. Anthropic and Gemini mappings are covered by local wire tests;
provider credentials are required for live API verification.

## Native model backends

`pkg/ext-darwin/int/model` contains a CoreML backend for verified `.mlmodel` artifacts and
float32 multi-array tensors (served by the external `xallet.app/tab/coreml` adapter guest).
Android has an optional TensorFlow Lite backend
for verified `.tflite` artifacts; the host app supplies its interpreter
runtime. Windows and Linux use an optional bounded ONNX Runtime CPU provider
guest in the external adapter repository `xallet.app/tab/onnxruntime` (backed
on Windows by `pkg/ext-windows/int/model`). The Android NNAPI class remains an
unavailable stub. CTN does not select a native provider automatically.
