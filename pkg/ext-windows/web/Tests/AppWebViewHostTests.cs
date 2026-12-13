using System.Collections.Concurrent;
using System.Text.Json.Nodes;
using Microsoft.Web.WebView2.Core;
using Webong.Ext.Web.Windows;

internal static class AppWebViewHostTests
{
    private const string ReviewedSource =
        """document.body.setAttribute("data-ext-marker", "approved"); return {marker: "approved"};""";

    public static void Run()
    {
        var previous = SynchronizationContext.Current;
        using var context = new TestUiContext();
        SynchronizationContext.SetSynchronizationContext(context);
        try { context.Run(ExerciseAsync()); }
        finally { SynchronizationContext.SetSynchronizationContext(previous); }
    }

    private static async Task ExerciseAsync()
    {
        var fixture = JsonNode.Parse(File.ReadAllText(Path.Combine(AppContext.BaseDirectory, "wire.json")))!.AsObject();
        var contract = fixture["contract"]!.AsObject();
        var target = fixture["describe"]!["input"]!["target"]!.GetValue<string>();
        var scriptId = fixture["request"]!["input"]!["scriptId"]!.GetValue<string>();
        var uiThread = Environment.CurrentManagedThreadId;
        var selected = new CoreWebView2();
        var control = new CoreWebView2();
        var allow = false;
        TaskCompletionSource<bool>? awaitingApproval = null;
        using var host = new AppWebViewHost((request, _) =>
        {
            Assert(Environment.CurrentManagedThreadId == uiThread, "approval escaped the WebView2 UI thread");
            Assert(request.Target == target && request.ScriptId == scriptId && request.DocumentUri.Host == "example.invalid",
                "approval did not identify the registered document");
            return awaitingApproval == null ? ValueTask.FromResult(allow) : new ValueTask<bool>(awaitingApproval.Task);
        });
        var scripts = new Dictionary<string, string> { [scriptId] = ReviewedSource };
        control.Profile.ProfileName = "control-profile";
        AssertThrows<ArgumentException>(() => host.Register(target, selected, control.Profile, scripts));
        var workspace = host.Register(target, selected, selected.Profile, scripts);

        var descriptor = AppWebViewHost.CreateDescriptor(new JsonObject { ["id"] = "fixture/webview", ["revision"] = "v1" });
        var service = descriptor["contracts"]![0]!;
        Assert(service["name"]!.GetValue<string>() == contract["name"]!.GetValue<string>() &&
               service["version"]!.GetValue<string>() == contract["version"]!.GetValue<string>() &&
               service["operations"]!.AsArray().Select(item => item!["name"]!.GetValue<string>()).SequenceEqual(
                   new[] { "describe", "request", "run" }.Select(caseName => fixture[caseName]!["operation"]!.GetValue<string>())),
            "descriptor differs from the shared peer contract");

        Task<JsonObject> Invoke(string caseName, JsonObject input, CancellationToken token = default) =>
            Task.Run(async () => await host.HandleAsync(new JsonObject
            {
                ["id"] = "fixture-1",
                ["contract"] = contract.DeepClone(),
                ["operation"] = fixture[caseName]!["operation"]!.GetValue<string>(),
                ["payload"] = input,
            }, DateTimeOffset.UtcNow.AddSeconds(5), token));

        async Task<string> Describe()
        {
            var response = await Invoke("describe", fixture["describe"]!["input"]!.DeepClone().AsObject());
            var description = response["payload"]!.AsObject();
            Assert(JsonNode.DeepEquals(description["profiles"], fixture["describe"]!["result"]!["profiles"]),
                "current profile differs from shared v1 isolated profile");
            Assert(description["futureProfiles"]!.AsArray().Count == 1 &&
                   JsonNode.DeepEquals(description["futureProfiles"]![0], fixture["describe"]!["result"]!["futureProfiles"]![1]),
                "advertised unavailable future profiles");
            return description["handle"]!.GetValue<string>();
        }

        static JsonObject ApprovalInput(string handle, string script) => new() { ["handle"] = handle, ["scriptId"] = script };
        async Task<string> Grant(string handle) => (await Invoke("request", ApprovalInput(handle, scriptId)))["payload"]!["grant"]!.GetValue<string>();
        JsonObject RunInput(string handle, string grant) => new()
        {
            ["handle"] = handle, ["scriptId"] = scriptId, ["grant"] = grant,
        };
        static string? Code(JsonObject response) => response["error"]?["code"]?.GetValue<string>();

        var handle = await Describe();
        Assert(await Describe() == handle, "same document lost its handle");
        Assert(Code(await Invoke("request", ApprovalInput(handle, scriptId))) == "denied", "denied approval issued a grant");
        allow = true;
        Assert(Code(await Invoke("request", ApprovalInput(handle, "missing-script"))) == "denied", "unregistered script was allowed");
        var grant = await Grant(handle);
        var result = await Invoke("run", RunInput(handle, grant));
        Assert(JsonNode.DeepEquals(result["payload"], fixture["run"]!["result"]), "script result differs from the shared fixture");
        Assert(selected.LastExecutedScript?.Contains(ReviewedSource, StringComparison.Ordinal) == true &&
               control.LastExecutedScript == null, "reviewed source reached the wrong WebView2");
        Assert(Code(await Invoke("run", RunInput(handle, grant))) == "denied", "grant was reusable");
        grant = await Grant(handle);
        host.RevokeGrants(target);
        Assert(Code(await Invoke("run", RunInput(handle, grant))) == "denied", "revoked grant still worked");

        var pendingStarted = new TaskCompletionSource();
        awaitingApproval = new TaskCompletionSource<bool>();
        selected.BeforeEvaluation = () => { pendingStarted.TrySetResult(); return Task.CompletedTask; };
        var pending = Invoke("request", ApprovalInput(handle, scriptId));
        await pendingStarted.Task;
        selected.Navigate();
        awaitingApproval.TrySetResult(true);
        Assert(Code(await pending) == "stale_handle", "navigation did not invalidate pending approval");
        selected.BeforeEvaluation = null;
        awaitingApproval = null;
        Assert(await Describe() != handle, "same-URL reload reused the old handle");

        handle = await Describe();
        grant = await Grant(handle);
        selected.Navigate(notify: false);
        Assert(Code(await Invoke("run", RunInput(handle, grant))) == "stale_handle" && selected.LastExecutedScript == null,
            "a reused renderer context ran a stale document's script");

        handle = await Describe();
        using (var cancel = new CancellationTokenSource())
        {
            awaitingApproval = new TaskCompletionSource<bool>();
            cancel.Cancel();
            Assert(Code(await Invoke("request", ApprovalInput(handle, scriptId), cancel.Token)) == "canceled",
                "canceled request reached the view");
            awaitingApproval = null;
        }
        grant = await Grant(handle);
        selected.FailRenderer();
        Assert(Code(await Invoke("run", RunInput(handle, grant))) == "stale_handle", "renderer failure left a live handle");

        var ownerScript = await selected.AddScriptToExecuteOnDocumentCreatedAsync("owner-script");
        var future = await workspace.InstallDocumentScriptAsync("registered", "reviewed-future-script");
        selected.PendingScript = new TaskCompletionSource<string>();
        var racing = workspace.InstallDocumentScriptAsync("pending", "pending-future-script");
        handle = await Describe();
        grant = await Grant(handle);
        host.Register(target, control, control.Profile, scripts);
        selected.PendingScript.TrySetResult("pending-native-id");
        try
        {
            await racing;
            throw new InvalidOperationException("pending future script survived detach");
        }
        catch (ObjectDisposedException) { }
        Assert(Code(await Invoke("run", RunInput(handle, grant))) == "stale_handle", "replacement kept a live handle");
        Assert(selected.Scripts.Keys.SequenceEqual(new[] { ownerScript }) && !selected.Scripts.ContainsKey(future.NativeId) &&
               control.Scripts.Count == 0, "detach touched owner/control scripts or leaked a future script");

        handle = await Describe();
        grant = await Grant(handle);
        control.Disposed = true;
        Assert(Code(await Invoke("run", RunInput(handle, grant))) == "stale_handle", "disposed controller kept a live handle");
        host.Unregister(target);
        Assert(Code(await Invoke("describe", new JsonObject { ["target"] = target })) == "not_found",
            "unregistered view was discoverable");

        var replacement = host.Register(target, selected, selected.Profile, scripts);
        handle = await Describe();
        await replacement.DisposeAsync();
        Assert(Code(await Invoke("request", ApprovalInput(handle, scriptId))) == "stale_handle",
            "disposing the workspace kept a live handle");
        Assert(Code(await Invoke("describe", new JsonObject { ["target"] = target })) == "not_found",
            "disposed workspace was discoverable");
    }

    private static void Assert(bool condition, string message)
    {
        if (!condition) throw new InvalidOperationException(message);
    }

    private static void AssertThrows<T>(Action work) where T : Exception
    {
        try { work(); }
        catch (T) { return; }
        throw new InvalidOperationException("Expected " + typeof(T).Name);
    }

    private sealed class TestUiContext : SynchronizationContext, IDisposable
    {
        private readonly BlockingCollection<(SendOrPostCallback Work, object? Value)> queue = new();

        public override void Post(SendOrPostCallback work, object? state) => queue.Add((work, state));

        public void Run(Task task)
        {
            while (!task.IsCompleted)
            {
                if (!queue.TryTake(out var item, TimeSpan.FromSeconds(10)))
                    throw new TimeoutException("WebView2 test dispatcher timed out");
                item.Work(item.Value);
            }
            task.GetAwaiter().GetResult();
        }

        public void Dispose() => queue.Dispose();
    }
}
