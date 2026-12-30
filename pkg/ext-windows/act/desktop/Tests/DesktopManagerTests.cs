using System.Net;
using System.Net.Sockets;
using System.Text.Json.Nodes;
using Webong.Ext.Desktop.Windows;

internal static class DesktopManagerTests
{
    private sealed class FakeVmInstance : IDesktopVmInstance
    {
        public string Desktop { get; } = NewHandle();
        public DesktopGuestOs GuestOs { get; }
        public string Boundary => "kernel";
        public DesktopState State { get; set; } = DesktopState.Running;
        public IReadOnlyList<DesktopDisplayInfo> Displays { get; }
        public DesktopFeatures Features { get; }
        public DesktopEventLog Events { get; }
        public List<(IReadOnlyList<string> Argv, IReadOnlyDictionary<string, string> Env)> Launched { get; } = [];
        public List<DesktopWindow> FakeWindows { get; set; } = [];
        public bool Stopped { get; private set; }
        public bool RefusesToStop { get; set; }
        public Dictionary<string, string> Answers { get; } = [];
        public List<string> Forwarded { get; } = [];

        public FakeVmInstance(DesktopVmSpec spec, int eventCapacity = 8)
        {
            GuestOs = spec.GuestOs;
            Displays =
            [
                new DesktopDisplayInfo
                {
                    Id = "display:0",
                    Bounds = new DesktopBounds(0, 0, spec.Width, spec.Height),
                    Scale = spec.Scale,
                    Primary = true,
                },
            ];
            Features = new DesktopFeatures
            {
                Capture = "available",
                Pointer = "available",
                Keyboard = "available",
                Accessibility = "unsupported",
                InputKinds = ["pointer-move", "pointer-click", "pointer-drag", "pointer-scroll", "keyboard-text", "keyboard-key"],
            };
            Events = new DesktopEventLog(eventCapacity);
        }

        public DesktopLaunchResponse Launch(IReadOnlyList<string> argv, IReadOnlyDictionary<string, string> environment, long timeoutMs, long withinMs)
        {
            Launched.Add((argv, environment));
            return new DesktopLaunchResponse { Pid = 4242, ProcessStartId = "hcs-gen-1" };
        }

        public IReadOnlyList<DesktopWindow> Windows(int limit, long withinMs) => FakeWindows.Take(limit).ToList();

        public DesktopWaitResponse Wait(string after, IReadOnlyList<string> events, int limit, long timeoutMs, long withinMs) =>
            Events.Read(after, events, limit);

        public DesktopState CurrentState(long withinMs) => State;

        public JsonObject Forward(string contract, string operation, JsonObject payload, long withinMs)
        {
            Forwarded.Add(operation);
            return JsonNode.Parse(Answers.GetValueOrDefault(operation, "{}"))!.AsObject();
        }

        public void Stop()
        {
            if (RefusesToStop) throw new DesktopException(DesktopErrorCode.Timeout, "the desktop's VM did not stop");
            Stopped = true;
            State = DesktopState.Ended;
        }

        public void Dispose() => Stop();
    }

    private sealed class FakeVmBackend(DesktopGuestOs guestOs) : IDesktopVmBackend
    {
        public DesktopGuestOs GuestOs => guestOs;
        public List<FakeVmInstance> Created { get; } = [];

        public IDesktopVmInstance CreateVm(DesktopVmSpec spec)
        {
            var vm = new FakeVmInstance(spec);
            Created.Add(vm);
            return vm;
        }
    }

    internal static void Run()
    {
        TestLifecycleAndEnvForwarding();
        TestQuotaAndSlotRelease();
        TestForwarding();
        TestGuest();
        TestEventLogDropped();
        TestHcsConfigAndHResultMapping();
        Console.WriteLine("PASS Windows DesktopManager, event ring, HCS v2 config and HRESULT mapping");
    }

    private static void TestLifecycleAndEnvForwarding()
    {
        var backend = new FakeVmBackend(DesktopGuestOs.Windows);
        using var manager = new DesktopManager(backend, maxDesktops: 4, hostEnvLookup: name => name switch
        {
            "LANG" => "en_US.UTF-8",
            "SECRET" => "never-forwarded",
            _ => null,
        });

        var created = manager.Create(new DesktopCreateRequest { Width = 1280, Height = 800, Scale = 1, TimeoutMs = 60_000 });
        Check(created.Boundary == "kernel", "boundary is kernel");
        Check(created.Features?.Keyboard == "available", "in-VM keyboard available");

        var described = manager.Describe(new DesktopHandleRequest { Desktop = created.Desktop });
        Check(described.State == "running", "initial state running");

        var launched = manager.Launch(new DesktopLaunchRequest
        {
            Desktop = created.Desktop,
            Argv = [@"C:\Windows\System32\notepad.exe"],
            Environment = ["LANG", "UNSET_VAR"],
            TimeoutMs = 5_000,
        });
        Check(launched.Pid == 4242, "launch pid");
        var vm = backend.Created[0];
        Check(vm.Launched.Count == 1 && vm.Launched[0].Env.Count == 1 && vm.Launched[0].Env["LANG"] == "en_US.UTF-8",
            "only named host environment variables forwarded");

        string winHandle = Guid.NewGuid().ToString("D").ToLowerInvariant();
        vm.FakeWindows =
        [
            new DesktopWindow
            {
                Window = winHandle,
                Id = "window:1",
                Pid = 4242,
                ProcessStartId = "hcs-gen-1",
                Bounds = new DesktopBounds(10, 20, 640, 480),
                OnScreen = true,
            },
        ];
        var listed = manager.Windows(new DesktopWindowsRequest { Desktop = created.Desktop, Limit = 16 });
        Check(listed.Windows?.Count == 1 && listed.Windows[0].Window == winHandle, "windows lists desktop window");

        var emptyWait = manager.Wait(new DesktopWaitRequest
        {
            Desktop = created.Desktop,
            After = "",
            Events = ["window-opened", "damage"],
            Limit = 16,
            TimeoutMs = 500,
        });
        Check(emptyWait.Events?.Count == 0 && emptyWait.Cursor == "c:0", "empty wait succeeds with cursor");

        vm.Events.Append(new DesktopEvent { Kind = "window-opened", Window = winHandle, Bounds = new DesktopBounds(10, 20, 640, 480) });
        vm.Events.Append(new DesktopEvent { Kind = "damage", Regions = [new DesktopBounds(0, 0, 64, 64)] });
        var got = manager.Wait(new DesktopWaitRequest
        {
            Desktop = created.Desktop,
            After = emptyWait.Cursor,
            Events = ["damage"],
            Limit = 16,
            TimeoutMs = 500,
        });
        Check(got.Events?.Count == 1 && got.Events[0].Kind == "damage" && got.Cursor == "c:2", "filtered wait advances cursor");

        vm.State = DesktopState.Ended;
        Check(manager.Describe(new DesktopHandleRequest { Desktop = created.Desktop }).State == "ended", "ended state reported");
        ExpectError("unavailable", () => manager.Windows(new DesktopWindowsRequest { Desktop = created.Desktop, Limit = 1 }));

        _ = manager.Destroy(new DesktopHandleRequest { Desktop = created.Desktop });
        Check(vm.Stopped, "destroy stops VM");
        ExpectError("stale", () => manager.Describe(new DesktopHandleRequest { Desktop = created.Desktop }));
    }

    private static void TestQuotaAndSlotRelease()
    {
        var backend = new FakeVmBackend(DesktopGuestOs.Linux);
        using var manager = new DesktopManager(backend, maxDesktops: 2);
        var req = new DesktopCreateRequest { Width = 1024, Height = 768, Scale = 1, TimeoutMs = 60_000 };
        var first = manager.Create(req);
        _ = manager.Create(req);
        ExpectError("limit", () => manager.Create(req));
        backend.Created[0].RefusesToStop = true;
        ExpectError("timeout", () => manager.Destroy(new DesktopHandleRequest { Desktop = first.Desktop }));
        ExpectError("limit", () => manager.Create(req));
        backend.Created[0].RefusesToStop = false;
        _ = manager.Destroy(new DesktopHandleRequest { Desktop = first.Desktop });
        _ = manager.Create(req);
    }

    private static string NewHandle() => Guid.NewGuid().ToString("D");

    private static void TestForwarding()
    {
        const string session = DesktopWire.SessionContract, media = DesktopWire.MediaContract;
        var backend = new FakeVmBackend(DesktopGuestOs.Linux);
        using var manager = new DesktopManager(backend);
        JsonObject Call(string contract, string operation, string payload) => manager.Forward(contract, operation, JsonNode.Parse(payload), 1_000);
        Check(Call(session, "discover", """{"pid":7,"limit":4}""")["windows"]!.AsArray().Count == 0, "no desktop, no windows");
        ExpectError("unavailable", () => Call(media, "endpoints", "{}"));

        var request = new DesktopCreateRequest { Width = 800, Height = 600, Scale = 1, TimeoutMs = 60_000 };
        _ = manager.Create(request);
        _ = manager.Create(request);
        var ordered = backend.Created.OrderBy(vm => vm.Desktop, StringComparer.Ordinal).ToList();
        var (first, second) = (ordered[0], ordered[1]);
        string window = NewHandle(), other = NewHandle(), opened = NewHandle();

        // Both have the PID, and the second one also claims the first one's window.
        first.Answers["discover"] = $$"""{"windows":[{"window":"{{window}}"}]}""";
        second.Answers["discover"] = $$"""{"windows":[{"window":"{{window}}"},{"window":"{{other}}"}]}""";
        Check(Call(session, "discover", """{"pid":7,"limit":2}""")["windows"]!.AsArray().Count == 2, "discover is limited");
        _ = Call(session, "bind", $$"""{"window":"{{window}}"}""");
        _ = Call(session, "capture", $$"""{"window":"{{other}}"}""");
        Check(first.Forwarded.SequenceEqual(["discover", "bind"]) && second.Forwarded.SequenceEqual(["discover", "capture"]),
            "a handle stays with the VM that issued it");

        second.Answers["open"] = $$"""{"session":"{{opened}}"}""";
        _ = Call(media, "open", $$"""{"endpoint":"{{second.Desktop}}"}""");
        _ = Call(media, "read", $$"""{"session":"{{opened}}"}""");
        Check(second.Forwarded.TakeLast(2).SequenceEqual(["open", "read"]), "media follows the desktop");

        ExpectError("invalid", () => Call(session, "bind", """{"window":"nothing"}"""));
        ExpectError("invalid", () => Call(session, "bind", "[]"));
        ExpectError("stale", () => Call(session, "bind", $$"""{"window":"{{NewHandle()}}"}"""));
        _ = manager.Destroy(new DesktopHandleRequest { Desktop = second.Desktop });
        ExpectError("stale", () => Call(media, "read", $$"""{"session":"{{opened}}"}"""));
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
            Check(guest.Call("c", "go", new JsonObject { ["timeout_ms"] = 30_000 }, 5_000)["a"]!.GetValue<int>() == 1, "answer");
            JsonNode sent;
            lock (requests) sent = JsonNode.Parse(requests[^1])!;
            Check(sent["surface"]!.GetValue<string>() == "action" && sent["plugin"]!["id"]!.GetValue<string>() == "g", "the call names the guest");
            Check(sent["payload"]!["timeout_ms"]!.GetValue<int>() == 4_500, "the guest must answer before the caller gives up");
            ExpectError("stale", () => guest.Call("c", "go", [], 1_000));
            ExpectError("unavailable", () => guest.Call("c", "go", [], 1_000));
            ExpectError("unsupported", () => guest.Call("c", "stop", [], 1_000));
            Check(guest.IsOpen, "a refusal keeps the desktop");
        }
        using (var silent = Guest(null, Hello))
        {
            ExpectError("timeout", () => silent.Call("c", "go", [], 50));
            Check(!silent.IsOpen, "a late answer ends the desktop");
            ExpectError("unavailable", () => silent.Call("c", "go", [], 50));
        }
        foreach (var answer in new[] { """{"apiVersion":"ext.io.pc/v1","id":"9","payload":{}}""", "nonsense", """{"apiVersion":"ext.io.pc/v1","id":"1"}""" })
        {
            using var wrong = Guest(null, Hello, answer);
            ExpectError("unavailable", () => wrong.Call("c", "go", [], 1_000));
            Check(!wrong.IsOpen, "a wrong answer ends the desktop");
        }
        ExpectError("unavailable", () => Guest(null, """{"apiVersion":"ext.io.pc/v1","id":"hello","payload":{}}"""));
    }

    private static void TestEventLogDropped()
    {
        var log = new DesktopEventLog(capacity: 2);
        for (int i = 1; i <= 4; i++)
            log.Append(new DesktopEvent { Kind = "damage", Regions = [new DesktopBounds(i, 0, 10, 10)] });
        var resp = log.Read("c:1", ["damage"], 16);
        Check(resp.Dropped == true && resp.Events?.Count == 2 && resp.Cursor == "c:4", "event log marks dropped");
    }

    private static void TestHcsConfigAndHResultMapping()
    {
        var spec = new DesktopVmSpec(Guid.NewGuid().ToString("D").ToLowerInvariant(), 1280, 800, 1, 60_000, DesktopGuestOs.Windows);
        var winJson = JsonNode.Parse(HcsVmBackend.BuildComputeSystemConfig(
            new HcsImageConfig(DesktopGuestOs.Windows, @"C:\images\base.vhdx"), spec, @"C:\tmp\disk.vhdx"))!.AsObject();
        Check(winJson["SchemaVersion"]?["Major"]?.GetValue<int>() == 2, "HCS schema v2");
        Check(winJson["VirtualMachine"]?["Chipset"]?["Uefi"] is not null, "Windows uses UEFI");
        Check(winJson["VirtualMachine"]?["Devices"]?["EnhancedModeVideo"] is null, "EnhancedModeVideo omitted so clipboard is isolated");
        Check(winJson["VirtualMachine"]?["Devices"]?["HvSocket"] is not null, "HvSocket configured");

        var linuxSpec = spec with { GuestOs = DesktopGuestOs.Linux };
        var linuxJson = JsonNode.Parse(HcsVmBackend.BuildComputeSystemConfig(
            new HcsImageConfig(DesktopGuestOs.Linux, @"C:\images\linux.vhdx", KernelPath: @"C:\images\vmlinux"),
            linuxSpec, @"C:\tmp\linux.vhdx"))!.AsObject();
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
