using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;
using System.Windows.Forms;
using EXT.IO.Host;
using Microsoft.Web.WebView2.Core;
using Microsoft.Web.WebView2.WinForms;
using Webong.Ext.Web.Windows;

internal static class Program
{
    private const string Page = "<!doctype html><html><body>Ext view fixture</body></html>";
    private static readonly TimeSpan Limit = TimeSpan.FromSeconds(15);

    [STAThread]
    private static int Main()
    {
        if (!Environment.UserInteractive)
            throw new InvalidOperationException("The WebView2 peer fixture requires an interactive Windows desktop.");
        var root = Directory.CreateTempSubdirectory("ext-webview-peer-");
        try
        {
            using var form = new Form { Text = "Ext WebView2 peer fixture", Width = 700, Height = 300 };
            using var selected = new WebView2 { Dock = DockStyle.Left, Width = 340 };
            using var control = new WebView2 { Dock = DockStyle.Fill };
            form.Controls.Add(control);
            form.Controls.Add(selected);
            Exception? failure = null;
            form.Shown += async (_, _) =>
            {
                try { await Run(selected, control, root.FullName); }
                catch (Exception error) { failure = error; }
                finally { form.Close(); }
            };
            Application.Run(form);
            if (failure is not null)
            {
                Console.Error.WriteLine(failure);
                return 1;
            }
            Console.WriteLine("PASS Windows WebView2 peer, reviewed script, profile isolation, stale references and detach");
            return 0;
        }
        finally
        {
            for (var attempt = 0; attempt < 20; attempt++)
            {
                try { root.Delete(recursive: true); break; }
                catch (IOException) when (attempt < 19) { Thread.Sleep(100); }
                catch (UnauthorizedAccessException) when (attempt < 19) { Thread.Sleep(100); }
            }
        }
    }

    private static async Task Run(WebView2 selected, WebView2 control, string root)
    {
        var environment = await CoreWebView2Environment.CreateAsync(null, Path.Combine(root, "profile"),
            new CoreWebView2EnvironmentOptions { AreBrowserExtensionsEnabled = true }).WaitAsync(Limit);
        async Task<CoreWebView2> Open(WebView2 control, string profile)
        {
            var options = environment.CreateCoreWebView2ControllerOptions();
            options.ProfileName = profile;
            await control.EnsureCoreWebView2Async(environment, options).WaitAsync(Limit);
            return control.CoreWebView2;
        }
        var approved = await Open(selected, "Selected");
        var bystander = await Open(control, "Control");
        await Navigate(approved);
        await Navigate(bystander);
        Check(approved.Profile.ProfileName != bystander.Profile.ProfileName, "profile setup selected the same profile");
        string? allow = null;
        using var app = new AppWebViewHost((request, _) =>
            ValueTask.FromResult(request.Target == "selected" && request.ScriptId == allow));
        var scripts = new Dictionary<string, string>
        {
            ["set-marker"] = "document.body.setAttribute('data-ext-proof', 'approved'); return document.body.dataset.extProof;",
        };
        var workspace = app.Register("selected", approved, approved.Profile, scripts);
        var folder = Directory.CreateDirectory(Path.Combine(root, "extension"));
        File.WriteAllText(Path.Combine(folder.FullName, "manifest.json"),
            """{"manifest_version":3,"version":"1.0","name":"Ext profile fixture"}""");
        var initialControl = (await bystander.Profile.GetBrowserExtensionsAsync().WaitAsync(Limit)).Select(item => item.Id).ToArray();
        var extension = await workspace.InstallExtensionAsync(folder.FullName).WaitAsync(Limit);
        Check((await workspace.ListExtensionsAsync().WaitAsync(Limit)).Any(item => item.Id == extension.Id)
            && initialControl.SequenceEqual((await bystander.Profile.GetBrowserExtensionsAsync().WaitAsync(Limit)).Select(item => item.Id)),
            "extension installation escaped the selected profile");
        await workspace.RemoveExtensionAsync(extension.Id).WaitAsync(Limit);

        var engine = new Engine(Setting("EXT_PLEDGE_LIBRARY"));
        var ledger = Setting("EXT_LEDGER_LIBRARY");
        var ledgerPath = Path.Combine(root, "ledger");
        var ledgerDirectory = new LedgerDirectory(ledger, ledgerPath);
        var identity = new JsonObject { ["id"] = "fixture/webview2", ["revision"] = "fixture-v1", ["version"] = "1.0.0" };
        var descriptor = AppWebViewHost.CreateDescriptor(identity);
        using var server = engine.LivePeerServer(descriptor, "windows-webview-fixture");
        using var stop = new CancellationTokenSource();
        server.StartServer();
        var pump = Task.Run(async () =>
        {
            while (server.Status().State is not ("closed" or "failed"))
            {
                foreach (var item in server.Events(50))
                {
                    switch (item.Kind)
                    {
                        case "peer_directory":
                            ledgerDirectory.Answer(server, item);
                            break;
                        case "peer_review":
                        case "peer_renew":
                            server.AnswerPolicy(item.Ticket, !stop.IsCancellationRequested);
                            break;
                        case "peer_invoke":
                            var data = item.Data!.AsObject();
                            var result = await app.HandleAsync(data["request"]!.AsObject(),
                                DateTimeOffset.FromUnixTimeMilliseconds(data["deadline_ms"]!.GetValue<long>()), stop.Token);
                            server.AnswerResult(item.Ticket, result);
                            break;
                    }
                }
            }
        });

        try
        {
            for (var elapsed = Stopwatch.StartNew(); server.Status().State != "ready"; await Task.Delay(25))
                if (elapsed.Elapsed >= Limit || pump.IsCompleted) throw new Exception("The Windows peer did not publish.");
            using var directory = engine.LivePeerDirectory();
            directory.StartList();
            var advertisement = (await Finish(directory, ledgerDirectory))!.AsArray().Single()!.AsObject();
            var digest = advertisement["binding_digest"]!.GetValue<string>();
            advertisement.Remove("binding_digest");
            LivePeer Client() => engine.LivePeerClient(advertisement, digest);
            using (var peer = Client())
            {
                peer.StartDescriptor();
                Check(JsonNode.DeepEquals(await Finish(peer, ledgerDirectory), descriptor), "the peer supplied a different descriptor");
            }

            async Task<JsonObject> Call(string operation, JsonObject payload, string? expected = null)
            {
                using var peer = Client();
                peer.StartCall(new JsonObject
                {
                    ["apiVersion"] = "ext.io.pc/v1",
                    ["id"] = Guid.NewGuid().ToString("D"),
                    ["plugin"] = identity.DeepClone(),
                    ["contract"] = new JsonObject { ["name"] = "web.view", ["version"] = "v1" },
                    ["operation"] = operation,
                    ["deadline"] = DateTimeOffset.UtcNow.AddSeconds(5).ToString("O"),
                    ["payload"] = payload.DeepClone(),
                });
                var response = (await Finish(peer, ledgerDirectory))!.AsObject();
                Check(response["error"]?["code"]?.GetValue<string>() == expected, operation + ": " + response.ToJsonString());
                return response["payload"]?.AsObject() ?? new JsonObject();
            }

            var target = new JsonObject { ["target"] = "selected" };
            var described = await Call("view.describe", target);
            Check(described["profiles"]?[0]?["world"]?.GetValue<string>() == "isolated", "incorrect advertised profile");
            var handle = described["handle"]!.GetValue<string>();
            var ask = new JsonObject { ["handle"] = handle, ["scriptId"] = "set-marker" };
            await Call("script.request", ask, "denied");
            allow = "set-marker";
            var grant = await Call("script.request", ask);
            var run = ask.DeepClone().AsObject();
            run["grant"] = grant["grant"]!.DeepClone();
            var answer = await Call("script.run", run);
            Check(answer["result"]?.GetValue<string>() == "approved", "selected view did not return the reviewed script result");
            const string marker = "document.body.getAttribute('data-ext-proof')";
            Check(await approved.ExecuteScriptAsync(marker).WaitAsync(Limit) == "\"approved\"" &&
                await bystander.ExecuteScriptAsync(marker).WaitAsync(Limit) == "null", "reviewed script affected the control view");

            await Navigate(approved);
            await Call("script.run", run, "stale_handle");
            var latest = await Call("view.describe", target);
            var next = ask.DeepClone().AsObject();
            next["handle"] = latest["handle"]!.DeepClone();
            app.Unregister("selected");
            await Call("script.request", next, "stale_handle");
            await Call("view.describe", target, "not_found");
            Check(await approved.ExecuteScriptAsync(marker).WaitAsync(Limit) == "null" &&
                await bystander.ExecuteScriptAsync(marker).WaitAsync(Limit) == "null", "detach disposed an app-owned view");
        }
        finally
        {
            stop.Cancel();
            server.Stop();
            await pump.WaitAsync(Limit);
        }
    }

    private static async Task Navigate(CoreWebView2 view)
    {
        var done = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        void Complete(object? _, CoreWebView2NavigationCompletedEventArgs args) => done.TrySetResult(args.IsSuccess);
        view.NavigationCompleted += Complete;
        try
        {
            view.NavigateToString(Page);
            Check(await done.Task.WaitAsync(Limit), "WebView2 could not load the fixture page");
        }
        finally { view.NavigationCompleted -= Complete; }
    }

    private static async Task<JsonNode?> Finish(LivePeer peer, LedgerDirectory directory)
    {
        for (var elapsed = Stopwatch.StartNew(); elapsed.Elapsed < Limit; await Task.Delay(25))
        {
            foreach (var item in peer.Events(0))
            {
                if (item.Ticket != 0 && item.Kind == "peer_directory")
                    directory.Answer(peer, item);
            }
            var status = peer.Status();
            if (status.State == "done") return status.Result;
            if (status.State == "failed") throw new Exception("Windows peer call failed: " + status.Code);
        }
        throw new TimeoutException("Windows peer call did not finish.");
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
        ? value : throw new InvalidOperationException($"Set {key} to an absolute path.");

    private static void Check(bool value, string message)
    {
        if (!value) throw new Exception(message);
    }
}
