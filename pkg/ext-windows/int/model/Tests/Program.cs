using System.Text;
using Ext.ML.Windows;

// A tiny ONNX Identity graph generated here keeps the native test independent
// of a downloaded model or a heavyweight model-authoring toolchain.
static byte[] Varint(ulong value)
{
    var bytes = new List<byte>();
    do {
        byte next = (byte)(value & 0x7f);
        value >>= 7;
        bytes.Add(value == 0 ? next : (byte)(next | 0x80));
    } while (value != 0);
    return bytes.ToArray();
}
static byte[] Number(int field, ulong value) => Varint((ulong)(field << 3)).Concat(Varint(value)).ToArray();
static byte[] Bytes(int field, byte[] value) => Varint((ulong)((field << 3) | 2)).Concat(Varint((ulong)value.Length)).Concat(value).ToArray();
static byte[] Text(int field, string value) => Bytes(field, Encoding.UTF8.GetBytes(value));
static byte[] Join(params byte[][] chunks) => chunks.SelectMany(bytes => bytes).ToArray();
static byte[] ValueInfo(string name, bool dynamic = false)
{
    var shape = Join(Bytes(1, Number(1, 1)), Bytes(1, dynamic ? Text(2, "n") : Number(1, 2)));
    var tensor = Join(Number(1, 1), Bytes(2, shape)); // FLOAT, shape [1,2]
    return Join(Text(1, name), Bytes(2, Bytes(1, tensor)));
}
static byte[] IdentityModel(bool dynamic = false, bool doubled = false)
{
    var node = doubled // Concat on axis 1 of x with itself
        ? Join(Text(1, "x"), Text(1, "x"), Text(2, "y"), Text(4, "Concat"), Bytes(5, Join(Text(1, "axis"), Number(3, 1), Number(20, 2))))
        : Join(Text(1, "x"), Text(2, "y"), Text(4, "Identity"));
    var graph = Join(Bytes(1, node), Text(2, "identity"), Bytes(11, ValueInfo("x", dynamic)), Bytes(12, ValueInfo("y", dynamic)));
    return Join(Number(1, 8), Text(2, "ext-test"), Bytes(7, graph), Bytes(8, Number(2, 13)));
}

var path = Path.Combine(Path.GetTempPath(), "ext-ml-identity-" + Guid.NewGuid().ToString("N") + ".onnx");
try
{
    File.WriteAllBytes(path, IdentityModel());
    using var ml = new SystemMl(path);
    var outputs = ml.Infer(new[] { MlTensor.FromFloat32(new[] { 1, 2 }, new[] { 2f, 3f }) });
    if (outputs.Length != 1 || outputs[0].Float32Values() is not [2f, 3f])
        throw new Exception("ONNX Identity inference returned the wrong tensor");
    using var bounded = new SystemMl(path, new MlPolicy(path, MaxTensorBytes: 4));
    try {
        bounded.Infer(new[] { MlTensor.FromFloat32(new[] { 1, 2 }, new[] { 2f, 3f }) });
        throw new Exception("input bound was not enforced");
    } catch (MlException e) when (e.Kind == MlExceptionKind.Invalid) { }

    Expect(MlExceptionKind.Invalid, new MlPolicy(path, DeviceKind: "tpu"));
    Expect(MlExceptionKind.Unavailable, new MlPolicy(path, DeviceKind: "npu"));
    foreach (var device in new[] { "gpu", "neuralEngine" })
    {
        if (!OperatingSystem.IsMacOS()) { Expect(MlExceptionKind.Unavailable, new MlPolicy(path, DeviceKind: device)); continue; }
        if (Run(new MlPolicy(path, DeviceKind: device), 2f, 3f) is not [2f, 3f]) throw new Exception($"wrong tensor on {device}");
    }

    File.WriteAllBytes(path, IdentityModel(dynamic: true));
    Expect(MlExceptionKind.Invalid, new MlPolicy(path));
    if (Run(new MlPolicy(path, AllowDynamicOutputs: true), 2f, 3f, 4f) is not [2f, 3f, 4f])
        throw new Exception("a dynamic output has the wrong tensor");
    File.WriteAllBytes(path, IdentityModel(dynamic: true, doubled: true));
    if (Run(new MlPolicy(path, AllowDynamicOutputs: true), 2f, 3f) is not [2f, 3f, 2f, 3f])
        throw new Exception("Concat has the wrong tensor");
    Expect(MlExceptionKind.Invalid, new MlPolicy(path, MaxTensorBytes: 12, AllowDynamicOutputs: true)); // 8 bytes in, 16 out
    Console.WriteLine("ONNX inference passed");
}
finally { File.Delete(path); }

static float[] Run(MlPolicy policy, params float[] values)
{
    using var ml = new SystemMl(policy.ModelFile, policy);
    return ml.Infer(new[] { MlTensor.FromFloat32(new[] { 1, values.Length }, values) })[0].Float32Values();
}
static void Expect(MlExceptionKind kind, MlPolicy policy)
{
    try { Run(policy, 2f, 3f); }
    catch (MlException e) when (e.Kind == kind) { return; }
    throw new Exception($"expected {kind} for {policy}");
}
