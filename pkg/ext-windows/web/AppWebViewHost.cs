using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using Microsoft.Web.WebView2.Core;

namespace Webong.Ext.Web.Windows;

/// <summary>One request to approve a reviewed script for an app-owned WebView2 document.</summary>
public sealed record WebViewScriptApproval(string Target, string ScriptId, Uri DocumentUri);

/// <summary>Registers app-owned WebView2 instances for the Ext web.view/v1 peer capability.</summary>
public sealed class AppWebViewHost : IDisposable
{
    private const int Capacity = 64;
    private const int MaxScriptBytes = 1_048_576;
    private const string ContractName = "web.view";
    private const string ContractVersion = "v1";
    private static readonly string[] Operations = ["view.describe", "script.request", "script.run"];
    private static readonly TimeSpan MaxCallTime = TimeSpan.FromSeconds(5);

    private readonly int uiThread = Environment.CurrentManagedThreadId;
    private readonly SynchronizationContext uiContext;
    private readonly Func<WebViewScriptApproval, CancellationToken, ValueTask<bool>> approve;
    private readonly TimeSpan grantLifetime;
    private readonly Dictionary<string, Registration> registrations = new(StringComparer.Ordinal);
    private int pendingApprovals;
    private bool closed;

    private sealed record Selection(string Handle, WebView2Document Document);
    private sealed record Grant(string Script, long Created);
    private sealed class ViewError(string code, string message) : Exception(message)
    {
        public string Code { get; } = code;
    }

    /// <summary>Construct on the initialized WebView2 UI thread with its dispatcher installed.</summary>
    public AppWebViewHost(Func<WebViewScriptApproval, CancellationToken, ValueTask<bool>> approve,
        TimeSpan? grantLifetime = null)
    {
        uiContext = SynchronizationContext.Current ?? throw new InvalidOperationException("A WebView2 UI context is required");
        if (uiContext.GetType() == typeof(SynchronizationContext))
            throw new InvalidOperationException("A WebView2 UI dispatcher is required");
        this.approve = approve ?? throw new ArgumentNullException(nameof(approve));
        this.grantLifetime = grantLifetime ?? TimeSpan.FromSeconds(30);
        if (this.grantLifetime <= TimeSpan.Zero || this.grantLifetime > TimeSpan.FromMinutes(1))
            throw new ArgumentOutOfRangeException(nameof(grantLifetime));
    }

    /// <summary>
    /// Registers exactly this view and its associated profile. The returned workspace offers
    /// app-only profile and future-document operations. Register again to replace the target.
    /// </summary>
    public WebView2Workspace Register(string target, CoreWebView2 view, CoreWebView2Profile profile,
        IReadOnlyDictionary<string, string> reviewedScripts)
    {
        CheckUiThread();
        ObjectDisposedException.ThrowIf(closed, this);
        ArgumentNullException.ThrowIfNull(view);
        ArgumentNullException.ThrowIfNull(profile);
        ArgumentNullException.ThrowIfNull(reviewedScripts);
        if (!ValidId(target))
            throw new ArgumentException("Invalid view target", nameof(target));
        // Use the profile reported by the selected view. The SDK may return a new
        // managed wrapper for the same underlying profile.
        var selectedProfile = view.Profile;
        if (!ReferenceEquals(selectedProfile, profile) &&
            (!string.Equals(selectedProfile.ProfilePath, profile.ProfilePath, StringComparison.OrdinalIgnoreCase) ||
             !string.Equals(selectedProfile.ProfileName, profile.ProfileName, StringComparison.Ordinal) ||
             selectedProfile.IsInPrivateModeEnabled != profile.IsInPrivateModeEnabled))
            throw new ArgumentException("Select the profile associated with this WebView2", nameof(profile));
        if (registrations.Count >= Capacity && !registrations.ContainsKey(target))
            throw new InvalidOperationException("Too many registered views");
        if (registrations.Any(pair => pair.Key != target && ReferenceEquals(pair.Value.View, view)))
            throw new InvalidOperationException("WebView2 is already registered");
        var scripts = new Dictionary<string, string>(StringComparer.Ordinal);
        var sourceBytes = 0;
        foreach (var (id, source) in reviewedScripts)
        {
            if (!ValidId(id) || string.IsNullOrEmpty(source) || scripts.Count == Capacity ||
                Encoding.UTF8.GetByteCount(source) > MaxScriptBytes - sourceBytes)
                throw new ArgumentException("Invalid reviewed scripts", nameof(reviewedScripts));
            scripts.Add(id, source);
            sourceBytes += Encoding.UTF8.GetByteCount(source);
        }
        if (scripts.Count == 0)
            throw new ArgumentException("Register at least one reviewed script", nameof(reviewedScripts));
        var entry = new Registration(view, selectedProfile, scripts, registration =>
        {
            if (registrations.GetValueOrDefault(target) == registration)
                registrations.Remove(target);
        });
        try
        {
            Unregister(target);
            registrations.Add(target, entry);
        }
        catch
        {
            entry.Close();
            throw;
        }
        return entry.Workspace;
    }

    /// <summary>Revokes the selected binding. The app retains its view and profile.</summary>
    public void Unregister(string target)
    {
        CheckUiThread();
        if (registrations.Remove(target, out var entry))
            entry.Close();
    }

    /// <summary>Revokes both pending approvals and unused grants for this target.</summary>
    public void RevokeGrants(string target)
    {
        CheckUiThread();
        if (registrations.TryGetValue(target, out var entry))
            entry.Revoke();
    }

    public void Dispose()
    {
        CheckUiThread();
        closed = true;
        foreach (var target in registrations.Keys.ToArray())
            Unregister(target);
    }

    /// <summary>Creates the descriptor passed to EXT.IO.Host for the app's own provider identity.</summary>
    public static JsonObject CreateDescriptor(JsonObject identity) => new()
    {
        ["apiVersion"] = "ext.io.pc/v1",
        ["identity"] = identity.DeepClone(),
        ["contracts"] = new JsonArray(new JsonObject
        {
            ["name"] = ContractName, ["version"] = ContractVersion,
            ["operations"] = new JsonArray(Operations.Select(name => (JsonNode)new JsonObject { ["name"] = name }).ToArray()),
        }),
    };

    /// <summary>
    /// Dispatches a verified and app-authorized Ext request to the owning UI thread.
    /// Pass the native invocation deadline and cancellation token from the publication.
    /// </summary>
    public async ValueTask<JsonObject> HandleAsync(JsonObject request, DateTimeOffset deadline,
        CancellationToken cancellationToken = default)
    {
        var id = ReadString(request, "id") ?? string.Empty;
        var remaining = deadline - DateTimeOffset.UtcNow;
        if (remaining <= TimeSpan.Zero)
            return ErrorResponse(id, "timeout", "WebView request expired");
        using var bounded = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        bounded.CancelAfter(remaining < MaxCallTime ? remaining : MaxCallTime);
        try
        {
            var latest = DateTimeOffset.UtcNow + MaxCallTime;
            var ends = deadline < latest ? deadline : latest;
            var payload = await DispatchAsync(() => InvokeAsync(request, ends, bounded.Token), bounded.Token).ConfigureAwait(false);
            return new JsonObject { ["apiVersion"] = "ext.io.pc/v1", ["id"] = id, ["payload"] = payload };
        }
        catch (OperationCanceledException)
        {
            return cancellationToken.IsCancellationRequested
                ? ErrorResponse(id, "canceled", "WebView request canceled")
                : ErrorResponse(id, "timeout", "WebView request expired");
        }
        catch (ViewError error)
        {
            return ErrorResponse(id, error.Code, error.Message);
        }
        catch (Exception)
        {
            return ErrorResponse(id, "operation_failed", "WebView operation failed");
        }
    }

    private Task<JsonObject> DispatchAsync(Func<Task<JsonObject>> work, CancellationToken token)
    {
        if (uiThread == Environment.CurrentManagedThreadId && SynchronizationContext.Current == uiContext)
            return work().WaitAsync(token);

        var done = new TaskCompletionSource<JsonObject>(TaskCreationOptions.RunContinuationsAsynchronously);
        uiContext.Post(async _ =>
        {
            try
            {
                CheckUiThread();
                token.ThrowIfCancellationRequested();
                done.TrySetResult(await work());
            }
            catch (Exception error)
            {
                done.TrySetException(error);
            }
        }, null);
        return done.Task.WaitAsync(token);
    }

    private async Task<JsonObject> InvokeAsync(JsonObject request, DateTimeOffset deadline, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (closed)
            throw new ViewError("closed", "view host is closed");
        if (request["contract"] is not JsonObject contract || ReadString(contract, "name") != ContractName ||
            ReadString(contract, "version") != ContractVersion)
            throw new ViewError("unsupported", "unsupported view contract");
        if (request["payload"] is not JsonObject payload)
            throw Invalid();
        switch (ReadString(request, "operation"))
        {
            case "view.describe":
                return await DescribeAsync(Require(payload, "target", 1), token);
            case "script.request":
                return await RequestAsync(Require(payload, "handle", 2), Require(payload, "scriptId", 2), token);
            case "script.run":
                return await RunAsync(Require(payload, "handle", 3), Require(payload, "scriptId", 3),
                    Require(payload, "grant", 3), deadline, token);
            default:
                throw new ViewError("unsupported", "unsupported view operation");
        }
    }

    private async Task<JsonObject> DescribeAsync(string target, CancellationToken token)
    {
        if (!registrations.TryGetValue(target, out var entry) || entry.Closed)
            throw new ViewError("not_found", "view is not registered");
        var generation = entry.Generation;
        void Check() => entry.Check(generation, token);
        var document = await InDocumentAsync(entry, () => WebView2Document.BindAsync(entry.View, entry.World, Check));
        Check();
        if (entry.Selected?.Document != document)
        {
            entry.Revoke();
            entry.Selected = new Selection(Guid.NewGuid().ToString("N"), document);
        }
        return new JsonObject
        {
            ["handle"] = entry.Selected.Handle,
            ["scriptIds"] = new JsonArray(entry.Scripts.Keys.Order(StringComparer.Ordinal).Select(id => (JsonNode?)id).ToArray()),
            ["profiles"] = new JsonArray(Profile("now", "main", "isolated")),
            ["futureProfiles"] = new JsonArray(Profile("document-start", "all", "page")),
        };
    }

    private async Task<JsonObject> RequestAsync(string handle, string script, CancellationToken token)
    {
        var (target, entry, selection) = Select(handle);
        if (!entry.Scripts.ContainsKey(script))
            throw Denied();
        if (pendingApprovals >= Capacity)
            throw Full();
        var generation = entry.Generation;
        var approvalEpoch = entry.ApprovalEpoch;
        void Check() => CheckSelection(entry, selection, generation, token);
        pendingApprovals++;
        try
        {
            await InDocumentAsync(entry, () => selection.Document.CheckAsync(entry.View, Check));
            bool allowed;
            try
            {
                var decision = approve(new WebViewScriptApproval(target, script, selection.Document.Uri), token);
                allowed = await decision.AsTask().WaitAsync(token);
            }
            catch (Exception) when (!token.IsCancellationRequested)
            {
                throw Denied();
            }
            Check();
            if (!allowed || entry.ApprovalEpoch != approvalEpoch)
                throw Denied();
            await InDocumentAsync(entry, () => selection.Document.CheckAsync(entry.View, Check));
            if (entry.ApprovalEpoch != approvalEpoch)
                throw Denied();

            foreach (var (key, value) in entry.Grants.ToArray())
                if (Expired(value)) entry.Grants.Remove(key);
            if (entry.Grants.Count >= Capacity)
                throw Full();
            var secret = Guid.NewGuid().ToString("N");
            entry.Grants.Add(secret, new Grant(script, Stopwatch.GetTimestamp()));
            return new JsonObject { ["grant"] = secret };
        }
        finally
        {
            pendingApprovals--;
        }
    }

    private async Task<JsonObject> RunAsync(string handle, string script, string token, DateTimeOffset deadline, CancellationToken cancellationToken)
    {
        var (_, entry, selection) = Select(handle);
        if (!entry.Grants.TryGetValue(token, out var grant) || grant.Script != script || !entry.Scripts.TryGetValue(script, out var source))
            throw Denied();
        entry.Grants.Remove(token);
        if (Expired(grant))
            throw Denied();
        var generation = entry.Generation;
        var result = await InDocumentAsync(entry, () => selection.Document.EvaluateAsync(entry.View, source, deadline,
            () => CheckSelection(entry, selection, generation, cancellationToken)));
        return new JsonObject { ["result"] = result };
    }

    private (string Target, Registration Entry, Selection Selection) Select(string handle)
    {
        foreach (var (target, entry) in registrations)
            if (!entry.Closed && entry.Selected is { } selected && selected.Handle == handle)
                return (target, entry, selected);
        throw Stale();
    }

    private static void CheckSelection(Registration entry, Selection expected, long generation, CancellationToken token)
    {
        entry.Check(generation, token);
        if (entry.Selected != expected)
            throw Stale();
    }

    private static async Task<T> InDocumentAsync<T>(Registration entry, Func<Task<T>> operation)
    {
        try { return await operation(); }
        catch (WebView2Document.StaleDocumentException)
        {
            entry.Invalidate();
            throw Stale();
        }
        catch (COMException error) when ((uint)error.HResult is 0x80010108 or 0x80000013)
        {
            entry.Close();
            throw Stale();
        }
        catch (COMException error) when ((uint)error.HResult == 0x8007139F)
        {
            entry.Invalidate();
            throw Stale();
        }
        catch (ObjectDisposedException)
        {
            entry.Close();
            throw Stale();
        }
    }

    private bool Expired(Grant grant) => Stopwatch.GetElapsedTime(grant.Created) >= grantLifetime;

    private static string? ReadString(JsonObject value, string key) =>
        value[key] is JsonValue text && text.TryGetValue<string>(out var result) ? result : null;

    private static string Require(JsonObject payload, string key, int count)
    {
        var value = ReadString(payload, key);
        return payload.Count == count && value != null && ValidId(value) ? value : throw Invalid();
    }

    private static bool ValidId(string value) =>
        value.Length is >= 1 and <= 128 && value.All(c => char.IsAsciiLetterOrDigit(c) || c is '.' or '_' or '-');

    private static JsonObject Profile(string timing, string frames, string world) =>
        new() { ["timing"] = timing, ["frames"] = frames, ["world"] = world };

    private static JsonObject ErrorResponse(string id, string code, string message) => new()
    {
        ["apiVersion"] = "ext.io.pc/v1",
        ["id"] = id,
        ["error"] = new JsonObject { ["code"] = code, ["message"] = message },
    };

    private static ViewError Invalid() => new("invalid", "invalid view operation payload");
    private static ViewError Denied() => new("denied", "script grant was denied or is no longer valid");
    private static ViewError Stale() => new("stale_handle", "view or document is no longer selected");
    private static ViewError Full() => new("capacity", "too many WebView script approvals");
    private void CheckUiThread()
    {
        if (uiThread != Environment.CurrentManagedThreadId)
            throw new InvalidOperationException("The registration must be used on the WebView2 UI thread");
    }

    private sealed class Registration
    {
        private readonly CoreWebView2Profile profile;
        private readonly Action<Registration> detached;
        private ulong? navigation;
        private bool closed;

        public Registration(CoreWebView2 view, CoreWebView2Profile profile, Dictionary<string, string> scripts,
            Action<Registration> detached)
        {
            View = view;
            this.profile = profile;
            this.detached = detached;
            Workspace = new WebView2Workspace(view, profile);
            Workspace.Disposed += Close;
            Scripts = scripts;
            try
            {
                View.NavigationStarting += OnNavigationStarting;
                View.NavigationCompleted += OnNavigationCompleted;
                View.SourceChanged += OnSourceChanged;
                View.ProcessFailed += OnProcessFailed;
                profile.Deleted += OnProfileDeleted;
            }
            catch
            {
                Close();
                throw;
            }
        }

        public CoreWebView2 View { get; }
        public WebView2Workspace Workspace { get; }
        public Dictionary<string, string> Scripts { get; }
        public string World { get; } = "ext-web-view-" + Guid.NewGuid().ToString("N");
        public Dictionary<string, Grant> Grants { get; } = new(StringComparer.Ordinal);
        public Selection? Selected { get; set; }
        public long ApprovalEpoch { get; private set; }
        public long Generation { get; private set; }
        public bool Closed => closed || Workspace.IsClosed;

        public void Check(long generation, CancellationToken token)
        {
            token.ThrowIfCancellationRequested();
            if (Closed || Generation != generation || navigation != null)
                throw Stale();
        }

        public void Revoke()
        {
            ApprovalEpoch++;
            Grants.Clear();
        }

        public void Invalidate()
        {
            Generation++;
            Selected = null;
            Revoke();
        }

        public void Close()
        {
            if (closed) return;
            closed = true;
            Invalidate();
            detached(this);
            Workspace.Disposed -= Close;
            // The owner may already have closed the controller or deleted the profile.
            IgnoreClosed(() => View.NavigationStarting -= OnNavigationStarting);
            IgnoreClosed(() => View.NavigationCompleted -= OnNavigationCompleted);
            IgnoreClosed(() => View.SourceChanged -= OnSourceChanged);
            IgnoreClosed(() => View.ProcessFailed -= OnProcessFailed);
            IgnoreClosed(() => profile.Deleted -= OnProfileDeleted);
            IgnoreClosed(() => Workspace.DisposeAsync().GetAwaiter().GetResult());
        }

        private static void IgnoreClosed(Action remove)
        {
            try { remove(); }
            catch (COMException error) when ((uint)error.HResult is 0x8007139F or 0x80010108 or 0x80000013) { }
            catch (ObjectDisposedException) { }
            catch (InvalidOperationException) { }
        }

        private void OnNavigationStarting(object? sender, CoreWebView2NavigationStartingEventArgs args)
        {
            navigation = args.NavigationId;
            Invalidate();
        }

        private void OnNavigationCompleted(object? sender, CoreWebView2NavigationCompletedEventArgs args)
        {
            if (navigation == args.NavigationId)
                navigation = null;
        }

        private void OnSourceChanged(object? sender, CoreWebView2SourceChangedEventArgs args) => Invalidate();

        private void OnProcessFailed(object? sender, CoreWebView2ProcessFailedEventArgs args)
        {
            navigation = null;
            Invalidate();
        }

        private void OnProfileDeleted(object? sender, object args) => Close();
    }
}
