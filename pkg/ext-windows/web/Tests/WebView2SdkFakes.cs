using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace Microsoft.Web.WebView2.Core;

public sealed class CoreWebView2
{
    public CoreWebView2Profile Profile { get; } = new();
    public Dictionary<string, string> Scripts { get; } = new();
    public string? LastExecutedScript { get; private set; }
    public event EventHandler<CoreWebView2NavigationStartingEventArgs>? NavigationStarting;
    public event EventHandler<CoreWebView2NavigationCompletedEventArgs>? NavigationCompleted;
    public event EventHandler<CoreWebView2SourceChangedEventArgs>? SourceChanged;
    public event EventHandler<CoreWebView2ProcessFailedEventArgs>? ProcessFailed;

    private readonly int uiThread = Environment.CurrentManagedThreadId;
    private ulong navigation;
    private string? documentToken;
    public Func<Task>? BeforeEvaluation { get; set; }
    public bool Disposed { get; set; }

    public void Navigate(bool notify = true)
    {
        if (notify) NavigationStarting?.Invoke(this, new(++navigation));
        else navigation++;
        documentToken = null;
        LastExecutedScript = null;
        if (notify)
        {
            SourceChanged?.Invoke(this, new());
            NavigationCompleted?.Invoke(this, new(navigation));
        }
    }

    public void FailRenderer()
    {
        ProcessFailed?.Invoke(this, new());
        Navigate(notify: false);
    }

    public async Task<string> CallDevToolsProtocolMethodAsync(string method, string json)
    {
        ObjectDisposedException.ThrowIf(Disposed, this);
        if (Environment.CurrentManagedThreadId != uiThread)
            throw new InvalidOperationException("WebView2 was accessed off its UI thread");
        if (method == "Page.getFrameTree")
            return new JsonObject { ["frameTree"] = new JsonObject
            {
                ["frame"] = new JsonObject { ["id"] = "frame", ["loaderId"] = navigation.ToString() }
            }}.ToJsonString();
        if (method == "Page.createIsolatedWorld")
            return """{"executionContextId":7}""";
        if (method != "Runtime.evaluate")
            throw new NotSupportedException(method);
        var parameters = JsonNode.Parse(json)!.AsObject();
        if (parameters["contextId"]?.GetValue<int>() != 7)
            throw new InvalidOperationException("Unexpected context");
        var expression = parameters["expression"]!.GetValue<string>();
        if (expression.Contains("Object.defineProperty(globalThis", StringComparison.Ordinal))
        {
            documentToken ??= Regex.Match(expression, "token: \"([a-f0-9]+)\"").Groups[1].Value;
            return EvaluationResult(new JsonObject { ["token"] = documentToken, ["url"] = "https://example.invalid/" });
        }
        if (BeforeEvaluation != null) await BeforeEvaluation();
        if (documentToken == null || !expression.Contains(documentToken, StringComparison.Ordinal))
            return EvaluationResult(new JsonObject { ["state"] = "stale" });
        if (expression.Contains("setAttribute", StringComparison.Ordinal))
        {
            LastExecutedScript = expression;
            return EvaluationResult(new JsonObject
            {
                ["state"] = "ok", ["result"] = new JsonObject { ["marker"] = "approved" },
            });
        }
        return EvaluationResult(new JsonObject { ["state"] = "ok", ["result"] = null });
    }

    private static string EvaluationResult(JsonObject value) => new JsonObject
    {
        ["result"] = new JsonObject { ["value"] = value },
    }.ToJsonString();

    public TaskCompletionSource<string>? PendingScript { get; set; }
    private int sequence;

    public async Task<string> AddScriptToExecuteOnDocumentCreatedAsync(string source)
    {
        var id = PendingScript != null ? await PendingScript.Task :
            (++sequence).ToString(System.Globalization.CultureInfo.InvariantCulture);
        Scripts[id] = source;
        return id;
    }

    public void RemoveScriptToExecuteOnDocumentCreated(string id) => Scripts.Remove(id);

    public Task<string> ExecuteScriptAsync(string source)
    {
        LastExecutedScript = source;
        return Task.FromResult("true");
    }
}

public sealed record CoreWebView2NavigationStartingEventArgs(ulong NavigationId);
public sealed record CoreWebView2NavigationCompletedEventArgs(ulong NavigationId);
public sealed class CoreWebView2SourceChangedEventArgs : EventArgs;
public sealed class CoreWebView2ProcessFailedEventArgs : EventArgs;

public sealed class CoreWebView2Profile
{
    public event EventHandler<object>? Deleted;
    public void Delete() => Deleted?.Invoke(this, new());
    public bool IsInPrivateModeEnabled { get; set; }
    public string ProfileName { get; set; } = "owner-profile";
    public string ProfilePath { get; set; } = "C:\\owner\\profile";
    public List<CoreWebView2BrowserExtension> Extensions { get; } = new();

    public Task<CoreWebView2BrowserExtension> AddBrowserExtensionAsync(string path)
    {
        var extension = new CoreWebView2BrowserExtension("test-id", "Test extension");
        Extensions.Add(extension);
        return Task.FromResult(extension);
    }

    public Task<IReadOnlyList<CoreWebView2BrowserExtension>> GetBrowserExtensionsAsync() =>
        Task.FromResult<IReadOnlyList<CoreWebView2BrowserExtension>>(
            Extensions.Where(item => !item.Removed).ToArray());
}

public sealed class CoreWebView2BrowserExtension
{
    public string Id { get; }
    public string Name { get; }
    public bool IsEnabled { get; private set; } = true;
    public bool Removed { get; private set; }

    public CoreWebView2BrowserExtension(string id, string name)
    {
        Id = id;
        Name = name;
    }

    public Task EnableAsync(bool enabled)
    {
        IsEnabled = enabled;
        return Task.CompletedTask;
    }

    public Task RemoveAsync()
    {
        Removed = true;
        return Task.CompletedTask;
    }
}
