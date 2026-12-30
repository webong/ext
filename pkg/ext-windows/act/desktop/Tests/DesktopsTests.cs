using System.Net;
using System.Net.Sockets;
using System.Text.Json.Nodes;
using Webong.Ext.Desktop.Windows;

internal static class DesktopsTests
{
    private sealed class FakeMachine : IDesktopMachine
    {
        public string Desktop { get; } = Guid.NewGuid().ToString("D");
        public bool IsRunning { get; set; } = true;
        public bool Stopped { get; private set; }
        public bool RefusesToStop { get; set; }
        public JsonNode? Asked { get; private set; }

        public string Call(string contract, string operation, string request, long withinMs)
        {
            Asked = JsonNode.Parse(request);
            return operation switch
            {
                "create" => $$$"""{"desktop":"{{{Desktop}}}","boundary":"process","displays":[{"id":"d","bounds":{"x":0,"y":0,"width":800,"height":600},"primary":true}],"features":{"capture":"available","pointer":"available","keyboard":"available","accessibility":"unsupported"}}""",
                "launch" => """{"pid":7,"process_start_id":"é"}""",
                "windows" => throw new InvalidOperationException("the machine broke"),
                _ => "nonsense",
            };
        }

        public void Stop()
        {
            if (RefusesToStop) throw new DesktopException(DesktopErrorCode.Timeout, "the machine did not stop");
            Stopped = true;
            IsRunning = false;
        }
    }

    private sealed class FakeBackend(int maxDesktops) : IDesktopBackend
    {
        public string Boundary => "kernel";
        public int MaxDesktops => maxDesktops;
        public List<FakeMachine> Opened { get; } = [];
        public List<DesktopSize> Sizes { get; } = [];
        public DesktopException? Refusal { get; set; }

        public IDesktopMachine Open(DesktopSize size, long withinMs)
        {
            if (Refusal is not null) throw Refusal;
            Sizes.Add(size);
            Opened.Add(new FakeMachine());
            return Opened[^1];
        }
    }

    internal static void Run()
    {
        TestCalls();
        TestStoppingAndLimits();
        TestGuest();
        TestHcsConfigAndHResultMapping();
        Console.WriteLine("PASS Windows desktops over lib/surface, the guest's session, HCS v2 config and HRESULT mapping");
    }

    private const string Create = """{"width":800,"height":600,"scale":2,"timeout_ms":60000}""";

    private static JsonNode Ask(Desktops desktops, string operation, string request, string contract = Desktops.DesktopContract) =>
        JsonNode.Parse(desktops.Call(contract, operation, request, 5_000))!;

    // What crosses between .NET and lib/surface. The rules themselves are tested there.

    private static void TestCalls()
    {
        var backend = new FakeBackend(2);
        using var desktops = new Desktops(backend, name => name switch { "LANG" => "é", "EMPTY" => "", "SECRET" => "no", _ => null });
        var made = Ask(desktops, "create", Create);
        var machine = backend.Opened[0];
        Check(backend.Sizes.SequenceEqual([new DesktopSize(800, 600, 2)]), "size");
        Check(made["desktop"]!.GetValue<string>() == machine.Desktop, "the guest's handle");
        Check(made["boundary"]!.GetValue<string>() == "kernel", "the backend knows the boundary, not the guest");
        string handle = $"\"desktop\":\"{machine.Desktop}\"";

        var launched = Ask(desktops, "launch", "{" + handle + ""","argv":["a"],"environment":["LANG","EMPTY","UNSET"],"timeout_ms":1000}""");
        Check(launched["process_start_id"]!.GetValue<string>() == "é", "text comes back whole");
        Check(JsonNode.DeepEquals(machine.Asked!["values"], new JsonObject { ["LANG"] = "é", ["EMPTY"] = "" }), "only named variables that are set");

        ExpectError("unavailable", () => Ask(desktops, "windows", "{" + handle + ""","limit":1}"""));
        ExpectError("invalid", () => Ask(desktops, "windows", "{" + handle + ""","limit":0}"""));
        ExpectError("invalid", () => Ask(desktops, "create", ""));
        ExpectError("unsupported", () => Ask(desktops, "fly", "{}"));
        ExpectError("unavailable", () => Ask(desktops, "endpoints", "{}", Desktops.MediaContract));

        machine.IsRunning = false;
        Check(Ask(desktops, "describe", "{" + handle + "}")["state"]!.GetValue<string>() == "ended", "ended");
    }

    private static void TestStoppingAndLimits()
    {
        var backend = new FakeBackend(1);
        var desktops = new Desktops(backend);
        backend.Refusal = new DesktopException(DesktopErrorCode.Denied, "no access");
        ExpectError("denied", () => Ask(desktops, "create", Create));
        backend.Refusal = null;
        _ = Ask(desktops, "create", Create);
        var first = backend.Opened[0];
        string handle = $$"""{"desktop":"{{first.Desktop}}"}""";
        first.RefusesToStop = true;
        ExpectError("timeout", () => Ask(desktops, "destroy", handle));
        ExpectError("limit", () => Ask(desktops, "create", Create));
        first.RefusesToStop = false;
        _ = Ask(desktops, "destroy", handle);
        ExpectError("stale", () => Ask(desktops, "describe", handle));

        _ = Ask(desktops, "create", Create);
        desktops.Dispose();
        Check(backend.Opened[1].Stopped, "disposing stops every desktop");
        desktops.Dispose();
    }

    private const string Hello = """{"apiVersion":"ext.io.pc/v1","id":"hello","payload":{"apiVersion":"ext.io.pc/v1","identity":{"id":"g","revision":"r"},"contracts":[{"name":"c","version":"v1","operations":[{"name":"go","surface":"action"}]}]}}""";

    /// <summary>A guest played by a peer that answers each request with the next of <paramref name="answers"/>, then falls silent.</summary>
    private static DesktopGuest Guest(List<string>? requests, params string[] answers)
    {
        using var listener = new Socket(AddressFamily.InterNetwork, SocketType.Stream, ProtocolType.Tcp);
        listener.Bind(new IPEndPoint(IPAddress.Loopback, 0));
        listener.Listen(1);
        var ours = new Socket(AddressFamily.InterNetwork, SocketType.Stream, ProtocolType.Tcp);
        ours.Connect(listener.LocalEndPoint!);
        var theirs = listener.Accept();
        new Thread(() =>
        {
            try
            {
                using var stream = new NetworkStream(theirs, ownsSocket: true);
                using var reader = new StreamReader(stream);
                for (int i = 0; reader.ReadLine() is { } line; i++)
                {
                    if (requests is not null)
                        lock (requests) requests.Add(line);
                    if (i < answers.Length) stream.Write(System.Text.Encoding.UTF8.GetBytes(answers[i] + "\n"));
                }
            }
            catch (IOException) { }
        }) { IsBackground = true }.Start();
        return new DesktopGuest(ours, 5_000);
    }

    private static void TestGuest()
    {
        List<string> requests = [];
        using (var guest = Guest(requests, Hello, """{"apiVersion":"ext.io.pc/v1","id":"1","payload":{"a":1}}""", """{"apiVersion":"ext.io.pc/v1","id":"2","error":{"code":"stale","message":"gone"}}""",
            """{"apiVersion":"ext.io.pc/v1","id":"3","error":{"code":"operation_failed","message":"no"}}"""))
        {
            Check(guest.Call("c", "go", """{"timeout_ms":30000}""", 5_000) == """{"a":1}""", "answer");
            JsonNode sent;
            lock (requests) sent = JsonNode.Parse(requests[^1])!;
            Check(sent["surface"]!.GetValue<string>() == "action" && sent["plugin"]!["id"]!.GetValue<string>() == "g", "the call names the guest");
            Check(sent["payload"]!["timeout_ms"]!.GetValue<int>() == 30_000, "the request goes as it is");
            ExpectError("stale", () => guest.Call("c", "go", "{}", 1_000));
            ExpectError("unavailable", () => guest.Call("c", "go", "{}", 1_000));
            ExpectError("unsupported", () => guest.Call("c", "stop", "{}", 1_000));
            Check(guest.IsOpen, "a refusal keeps the desktop");
        }
        using (var silent = Guest(null, Hello))
        {
            ExpectError("timeout", () => silent.Call("c", "go", "{}", 50));
            Check(!silent.IsOpen, "a late answer ends the desktop");
            ExpectError("unavailable", () => silent.Call("c", "go", "{}", 50));
        }
        foreach (var answer in new[] { """{"apiVersion":"ext.io.pc/v1","id":"9","payload":{}}""", "nonsense", """{"apiVersion":"ext.io.pc/v1","id":"1"}""" })
        {
            using var wrong = Guest(null, Hello, answer);
            ExpectError("unavailable", () => wrong.Call("c", "go", "{}", 1_000));
            Check(!wrong.IsOpen, "a wrong answer ends the desktop");
        }
        ExpectError("unavailable", () => Guest(null, """{"apiVersion":"ext.io.pc/v1","id":"hello","payload":{}}"""));
    }

    private static void TestHcsConfigAndHResultMapping()
    {
        var winJson = JsonNode.Parse(HcsVmBackend.BuildComputeSystemConfig(
            new HcsImageConfig(DesktopGuestOs.Windows, @"C:\images\base.vhdx"), @"C:\tmp\disk.vhdx"))!.AsObject();
        Check(winJson["SchemaVersion"]?["Major"]?.GetValue<int>() == 2, "HCS schema v2");
        Check(winJson["VirtualMachine"]?["Chipset"]?["Uefi"] is not null, "Windows uses UEFI");
        Check(winJson["VirtualMachine"]?["Devices"]?["EnhancedModeVideo"] is null, "EnhancedModeVideo omitted so clipboard is isolated");
        Check(winJson["VirtualMachine"]?["Devices"]?["HvSocket"] is not null, "HvSocket configured");

        var linuxJson = JsonNode.Parse(HcsVmBackend.BuildComputeSystemConfig(
            new HcsImageConfig(DesktopGuestOs.Linux, @"C:\images\linux.vhdx", KernelPath: @"C:\images\vmlinux"),
            @"C:\tmp\linux.vhdx"))!.AsObject();
        Check(linuxJson["VirtualMachine"]?["Chipset"]?["LinuxKernelDirect"]?["KernelFilePath"]?.GetValue<string>() == @"C:\images\vmlinux",
            "Linux uses LinuxKernelDirect");
        Check(linuxJson["VirtualMachine"]?["Chipset"]?["LinuxKernelDirect"]?["KernelCmdLine"]?.GetValue<string>() ==
            HcsImageConfig.LinuxCommandLine + " ext.port=5001", "the guest gets its port");
        Check(linuxJson["ShouldTerminateOnLastHandleClosed"]?.GetValue<bool>() == true, "the VM ends with this process");
        Check(new HcsImageConfig(DesktopGuestOs.Linux, "").ControlServiceId == new Guid("00001389-facb-11e6-bd58-64006a7986d3"), "vsock port 5001");

        Check(HcsVmBackend.MapHResult(unchecked((int)0x80070005), "op").Code == "denied", "E_ACCESSDENIED -> denied");
        Check(HcsVmBackend.MapHResult(unchecked((int)0x800705B4), "op").Code == "timeout", "ERROR_TIMEOUT -> timeout");
        Check(HcsVmBackend.MapHResult(unchecked((int)0x8037010E), "op").Code == "stale", "HCS_E_SYSTEM_NOT_FOUND -> stale");
        Check(HcsVmBackend.MapHResult(unchecked((int)0x80070057), "op").Code == "invalid", "E_INVALIDARG -> invalid");
    }

    private static void ExpectError(string code, Action action)
    {
        try { action(); }
        catch (DesktopException ex) when (ex.Code == code) { return; }
        throw new Exception($"Expected DesktopException({code})");
    }

    private static void Check(bool ok, string message)
    {
        if (!ok) throw new Exception(message);
    }
}
