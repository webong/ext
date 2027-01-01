# Windows ML

`pkg/ext-windows/int/model/SystemMl.cs` contains a bounded ONNX inference backend for Windows, Linux and macOS,
exposed through the `onnxruntime` adapter. `EXT.IO.Windows.ML.csproj` supplies the optional
`Microsoft.ML.OnnxRuntime` runtime.

`SystemMl` accepts an explicit model file path and policy. It validates float32
input shapes and byte bounds, runs all model outputs, and releases native
session resources. It does not download models, select devices, authorize
access, or expose a remote protocol.

The caller names the device in `MlPolicy.DeviceKind`:

| Device | Runs on |
| --- | --- |
| `cpu`, the default | The CPU, everywhere |
| `gpu` | The GPU through Core ML, on macOS |
| `neuralEngine` | The Apple Neural Engine through Core ML, on macOS |
| `npu` | Nothing yet |

A device that isn't there is `Unavailable`. The library never falls back to the CPU by itself, but ONNX Runtime
runs on the CPU the parts of a model that the device can't, and Core ML itself decides what
the Neural Engine takes.

The Neural Engine computes in 16-bit floats, so its results differ from the CPU's. On an M3 Pro, a 640x640 `yolo11n` took
28 ms on the CPU, 5 to 8 ms on the GPU with the same results, and 6 ms on the Neural Engine with class scores up to 0.05
and boxes up to 0.7 pixels away.

Vendors' runtimes, such as CUDA, TensorRT and OpenVINO, are not part of this library. Each belongs to an adapter that
serves `ext.intelligence.tensor/v1` itself, and a caller reaches it over Ext like any other provider.

Output shapes must be fixed, so that their size can be checked before the model runs. `AllowDynamicOutputs`
takes other models, and checks the size afterwards. ONNX Runtime has allocated the output by then, so use it in a
process that may run out of memory, such as a guest. An output with no elements is refused.

The provider guests live in [`xallet.app/tab/onnxruntime`](https://github.com/xallet/tab/tree/main/onnxruntime).
They consume the published library, serve `ext.intelligence.tensor/v1` over Ext JSON lines,
and verify model manifests and artifact hashes before inference. See the adapter
README for standalone builds and installation.

```csharp
using EXT.IO.Kit.ML;

var policy = new MlPolicy("model.onnx", DeviceKind: "cpu");
using var ml = new SystemMl(policy.ModelFile, policy);
using var session = ml.LoadSession();
var outputs = ml.Infer(new[] { MlTensor.FromFloat32(new[] { 1, 3, 224, 224 }, input) });
```

## Install

`EXT.IO.Windows.ML` is released as a NuGet package of that name, at the version of the `ext-windows-vX.Y.Z` tag
(see [module versioning](https://github.com/webong/ext/blob/main/docs/module-versioning.md)). The types are in the namespace `EXT.IO.Kit.ML`.

```powershell
dotnet add package EXT.IO.Windows.ML
```

The package is attached to the GitHub release of its tag with a checksum file and a provenance
attestation, and is pushed to a NuGet feed when the repository is configured with one.
