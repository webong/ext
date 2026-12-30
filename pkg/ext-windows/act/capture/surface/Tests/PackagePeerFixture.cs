using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using EXT.IO.Host;
using Webong.Ext.System.Windows;

internal static class PackagePeerFixture
{
    private const string Package = "system.surface.windows";
    private const string Contract = WindowSession.Contract;
    private static readonly TimeSpan Deadline = TimeSpan.FromSeconds(15);

    internal static async Task Run(WindowReference selected, NativeFixture.FixtureWindows fixture, nint first, nint second)
    {
        var ext = Setting("EXT_SURFACE_EXT");
        var archive = Setting("EXT_SURFACE_PACKAGE");
        var native = Setting("EXT_PLEDGE_LIBRARY");
        var ledger = Setting("EXT_LEDGER_LIBRARY");
        var root = Directory.CreateTempSubdirectory("ext-surface-peer-");
        var services = new List<Process>();
        try
        {
            var ledgerPath = Path.Combine(root.FullName, "ledger");
            var ledgerDirectory = new LedgerDirectory(ledger, ledgerPath);
            var engine = new Engine(native);
            string archiveDigest;
            using (var source = File.OpenRead(archive))
                archiveDigest = Convert.ToHexString(SHA256.HashData(source)).ToLowerInvariant();
            await RunCommand("package", "install", archive, "--sha256", archiveDigest);
            await RunCommand("package", "trust", Package);

            var firstPeer = await StartService();
            var advertisement = await Select();
            var descriptor = await Exchange(advertisement, peer => peer.StartDescriptor());
            if (!JsonNode.DeepEquals(advertisement["descriptor"], descriptor))
                throw new Exception("The verified descriptor differs from its directory binding.");

            var bound = await Bind(advertisement, selected);
            var handle = bound["window"]!.GetValue<string>();
            var capture = SessionFixture.CaptureRequest(handle, 2_000_000);
            capture["max_bytes"] = 1 << 20;
            var image = await Call(advertisement, "capture", capture);
            Check(image["image"]?["width"]?.GetValue<int>() == selected.Bounds.Width
                && image["geometry"]?["pixel_height"]?.GetValue<int>() == selected.Bounds.Height,
                "packaged capture returned the selected window's geometry");
            var input = SessionFixture.InputRequest(handle, image["capture"]!.GetValue<string>(), new JsonObject
            {
                ["kind"] = "pointer-click",
                ["point"] = new JsonObject
                {
                    ["x"] = selected.Bounds.Width * 3 / 4, ["y"] = selected.Bounds.Height * 3 / 4,
                }
            });

            Check(fixture.Focus(second, first), "could not focus the control window");
            await Call(advertisement, "input", input, "not_focused");
            Check(fixture.Focus(first, second), "could not focus the selected window");
            var baseline = fixture.ButtonMessages.Length;
            fixture.SwitchFocusOnPress = true;
            await Call(advertisement, "input", input);
            fixture.SwitchFocusOnPress = false;
            Check(fixture.ButtonMessages.Skip(baseline).SequenceEqual(new[] { (first, 0x0201u), (first, 0x0202u) }),
                "the selected fixture did not receive both button messages exclusively");
            Check(fixture.Protect(first, true), "could not enable Windows display affinity");
            try { await Call(advertisement, "capture", capture, "denied"); }
            finally { Check(fixture.Protect(first, false), "could not clear Windows display affinity"); }

            await Call(advertisement, "close", SessionFixture.Request(handle));
            await Call(advertisement, "describe", SessionFixture.Request(handle), "stale");
            Check(fixture.Exists(first) && fixture.Exists(second), "closing the binding destroyed a target window");

            await StopService(firstPeer);
            var secondPeer = await StartService();
            var next = await Select();
            await Call(next, "describe", SessionFixture.Request(handle), "stale");
            var nextBound = await Bind(next, selected);
            Check(fixture.Move(first), "could not move the selected window");
            await Call(next, "describe", SessionFixture.Request(nextBound["window"]!.GetValue<string>()), "stale");

            await StopService(secondPeer);
            var thirdPeer = await StartService();
            var last = await Select();
            var closing = await Bind(last, new WindowSurface().ObserveWindow(first));
            Check(fixture.Close(first), "could not close the selected window");
            await Call(last, "describe", SessionFixture.Request(closing["window"]!.GetValue<string>()), "stale");
            Check(fixture.Exists(second), "the control window did not survive peer activity");
            await StopService(thirdPeer);

            // The desktop's contract runs on the libraries sealed into the package.
            var desktopPeer = await StartService(UserDesktop.Contract);
            var desktop = await Select();
            UserDesktopFixture.Follow(fixture, second, (op, request) => Call(desktop, op, request).GetAwaiter().GetResult());
            await StopService(desktopPeer);

            async Task<JsonObject> Bind(JsonObject ad, WindowReference target)
            {
                var candidates = await Call(ad, "discover", new JsonObject { ["pid"] = target.ProcessId, ["limit"] = 32 });
                var pick = candidates["windows"]!.AsArray().Single(window => window!["id"]!.GetValue<string>() == target.Id);
                return await Call(ad, "bind", SessionFixture.Request(pick!["window"]!.GetValue<string>()));
            }

            async Task<JsonObject> Call(JsonObject ad, string op, JsonObject payload, string? expected = null)
            {
                var descriptor = ad["descriptor"]!.AsObject();
                var contract = descriptor["contracts"]!.AsArray().Single()!;
                var operation = contract["operations"]!.AsArray().Single(item => item!["name"]!.GetValue<string>() == op)!;
                var request = new JsonObject
                {
                    ["apiVersion"] = "ext.io.pc/v1",
                    ["id"] = Guid.NewGuid().ToString("D"),
                    ["plugin"] = descriptor["identity"]!.DeepClone(),
                    ["contract"] = new JsonObject { ["name"] = contract["name"]!.DeepClone(), ["version"] = "v1" },
                    ["operation"] = op,
                    ["surface"] = operation["surface"]!.DeepClone(),
                    ["deadline"] = DateTimeOffset.UtcNow.AddSeconds(5).ToString("O"),
                    ["payload"] = payload.DeepClone(),
                };
                var response = (await Exchange(ad, peer => peer.StartCall(request)))!.AsObject();
                var actual = response["error"]?["code"]?.GetValue<string>();
                if (actual != expected) throw new Exception($"{op} returned {response.ToJsonString()}, expected {expected ?? "success"}");
                return response["payload"]?.AsObject() ?? new JsonObject();
            }

            async Task<JsonNode?> Exchange(JsonObject advertisement, Action<LivePeer> start)
            {
                var ad = advertisement.DeepClone().AsObject();
                var digest = ad["binding_digest"]!.GetValue<string>();
                ad.Remove("binding_digest");
                using var peer = engine.LivePeerClient(ad, digest);
                start(peer);
                return await Finish(peer, ledgerDirectory);
            }

            async Task<JsonObject> Select()
            {
                for (var elapsed = Stopwatch.StartNew(); elapsed.Elapsed < Deadline; await Task.Delay(100))
                {
                    using var peer = engine.LivePeerDirectory();
                    peer.StartList();
                    var registrations = (await Finish(peer, ledgerDirectory))!.AsArray();
                    if (registrations.Count == 1) return registrations[0]!.AsObject();
                }
                throw new TimeoutException("Expected one live package registration after the previous lease expired.");
            }

            Process Command(params string[] args)
            {
                var start = new ProcessStartInfo(ext)
                {
                    WorkingDirectory = root.FullName,
                    RedirectStandardOutput = true,
                    RedirectStandardError = true,
                    UseShellExecute = false,
                };
                start.Environment["EXT_HOME"] = Path.Combine(root.FullName, "home");
                start.Environment["EXT_LEDGER_PATH"] = ledgerPath;
                foreach (var arg in args) start.ArgumentList.Add(arg);
                return Process.Start(start) ?? throw new Exception("Ext could not be started.");
            }

            async Task RunCommand(params string[] args)
            {
                using var cmd = Command(args);
                var output = cmd.StandardOutput.ReadToEndAsync();
                var errors = cmd.StandardError.ReadToEndAsync();
                try
                {
                    await cmd.WaitForExitAsync().WaitAsync(Deadline);
                    Check(cmd.ExitCode == 0, $"Ext {args[0]} failed: {await output} {await errors}");
                }
                finally { await StopService(cmd); }
            }

            async Task<Process> StartService(string contract = Contract)
            {
                var service = Command("package", "serve", Package, contract + "@v1");
                try
                {
                    var ready = await service.StandardOutput.ReadLineAsync().WaitAsync(Deadline);
                    Check(ready?.StartsWith("serving ", StringComparison.Ordinal) == true,
                        "Ext did not serve the package: " + (service.HasExited ? await service.StandardError.ReadToEndAsync() : ready));
                    services.Add(service);
                    return service;
                }
                catch
                {
                    await StopService(service);
                    service.Dispose();
                    throw;
                }
            }
        }
        finally
        {
            foreach (var service in services)
            {
                using (service) await StopService(service);
            }
            root.Delete(recursive: true);
        }
    }

    private static async Task StopService(Process process)
    {
        if (!process.HasExited) process.Kill(entireProcessTree: true);
        await process.WaitForExitAsync().WaitAsync(Deadline);
    }

    private static async Task<JsonNode?> Finish(LivePeer peer, LedgerDirectory directory)
    {
        for (var elapsed = Stopwatch.StartNew(); elapsed.Elapsed < Deadline; await Task.Delay(25))
        {
            foreach (var item in peer.Events(0))
            {
                if (item.Ticket != 0 && item.Kind == "peer_directory")
                    directory.Answer(peer, item);
            }
            var status = peer.Status();
            if (status.State == "done") return status.Result;
            if (status.State == "failed") throw new Exception($"Peer exchange failed: {status.Code}");
        }
        throw new TimeoutException("Peer exchange did not finish.");
    }

    private sealed class LedgerDirectory
    {
        private static readonly HashSet<string> Operations = ["peer_list", "peer_publish", "peer_withdraw"];

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int OpenFn(byte[] config, nuint len, out ulong handle);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int CallFn(ulong handle, byte[] op, byte[] input, nuint len, out nint output, out nuint outputLen);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int CloseFn(ulong handle);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void FreeFn(nint ptr);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate nint CodeNameFn(int code);

        private readonly OpenFn open;
        private readonly CallFn call;
        private readonly CloseFn close;
        private readonly FreeFn free;
        private readonly CodeNameFn codeName;
        private readonly byte[] config;

        public LedgerDirectory(string libraryPath, string ledgerPath)
        {
            var lib = NativeLibrary.Load(libraryPath);
            open = Marshal.GetDelegateForFunctionPointer<OpenFn>(NativeLibrary.GetExport(lib, "ext_ledger_open"));
            call = Marshal.GetDelegateForFunctionPointer<CallFn>(NativeLibrary.GetExport(lib, "ext_ledger_call"));
            close = Marshal.GetDelegateForFunctionPointer<CloseFn>(NativeLibrary.GetExport(lib, "ext_ledger_close"));
            free = Marshal.GetDelegateForFunctionPointer<FreeFn>(NativeLibrary.GetExport(lib, "ext_ledger_free"));
            codeName = Marshal.GetDelegateForFunctionPointer<CodeNameFn>(NativeLibrary.GetExport(lib, "ext_ledger_code_name"));
            config = Encoding.UTF8.GetBytes(new JsonObject
            {
                ["object"] = "store",
                ["backend"] = "file",
                ["path"] = ledgerPath,
            }.ToJsonString());
        }

        public void Answer(LivePeer peer, PeerEvent item)
        {
            var data = item.Data!.AsObject();
            var operation = data["operation"]?.GetValue<string>() ?? "";
            if (!Operations.Contains(operation))
            {
                peer.AnswerError(item.Ticket, "unsupported", "not a directory operation");
                return;
            }
            var payload = Encoding.UTF8.GetBytes((data["input"] ?? new JsonObject()).ToJsonString());
            var opBytes = Encoding.UTF8.GetBytes(operation + "\0");
            var status = open(config, (nuint)config.Length, out var handle);
            JsonNode? result = null;
            if (status == 0)
            {
                nint output = 0;
                try
                {
                    status = call(handle, opBytes, payload, (nuint)payload.Length, out output, out var size);
                    if (status == 0 && output != 0 && size > 0)
                    {
                        var bytes = new byte[checked((int)size)];
                        Marshal.Copy(output, bytes, 0, bytes.Length);
                        result = JsonNode.Parse(bytes);
                    }
                }
                finally
                {
                    if (output != 0) free(output);
                    close(handle);
                }
            }
            if (status != 0)
            {
                var code = Marshal.PtrToStringUTF8(codeName(status)) ?? "io";
                peer.AnswerError(item.Ticket, code, "the directory refused " + operation);
                return;
            }
            peer.AnswerResult(item.Ticket, result);
        }
    }

    private static string Setting(string key) => Environment.GetEnvironmentVariable(key) is { } value && Path.IsPathFullyQualified(value)
        ? value : throw new Exception($"Set {key} to an absolute path.");

    private static void Check(bool ok, string description)
    {
        if (!ok) throw new Exception(description);
    }
}
