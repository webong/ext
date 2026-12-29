namespace Webong.Ext.Desktop.Windows;

public enum DesktopGuestOs
{
    Windows,
    Linux,
}

public sealed record DesktopVmSpec(
    string Handle,
    int Width,
    int Height,
    double Scale,
    long TimeoutMs,
    DesktopGuestOs GuestOs);

public interface IDesktopVmInstance : IDisposable
{
    DesktopGuestOs GuestOs { get; }
    string Boundary { get; }
    DesktopState State { get; }
    IReadOnlyList<DesktopDisplayInfo> Displays { get; }
    DesktopFeatures Features { get; }

    DesktopLaunchResponse Launch(IReadOnlyList<string> argv, IReadOnlyDictionary<string, string> environment, long timeoutMs);
    IReadOnlyList<DesktopWindow> Windows(int limit);
    DesktopWaitResponse Wait(string after, IReadOnlyList<string> events, int limit, long timeoutMs);
    void Stop();
}

public interface IDesktopVmBackend
{
    DesktopGuestOs GuestOs { get; }
    IDesktopVmInstance CreateVm(DesktopVmSpec spec);
}

/// <summary>Bounded in-memory event ring producing opaque <c>c:&lt;seq&gt;</c> cursors.</summary>
public sealed class DesktopEventLog
{
    private readonly object gate = new();
    private readonly int capacity;
    private readonly Queue<(ulong Sequence, DesktopEvent Event)> entries = new();
    private ulong nextSequence = 1;
    private ulong droppedBefore;

    public DesktopEventLog(int capacity = 1024) => this.capacity = Math.Max(1, capacity);

    public void Append(DesktopEvent ev)
    {
        lock (gate)
        {
            ulong seq = nextSequence++;
            entries.Enqueue((seq, ev));
            while (entries.Count > capacity)
            {
                var evicted = entries.Dequeue();
                droppedBefore = evicted.Sequence;
            }
        }
    }

    public DesktopWaitResponse Read(string after, IReadOnlyList<string> eventKinds, int limit)
    {
        lock (gate)
        {
            ulong afterSeq;
            if (string.IsNullOrEmpty(after))
            {
                afterSeq = 0;
            }
            else if (after.StartsWith("c:", StringComparison.Ordinal) &&
                     ulong.TryParse(after.AsSpan(2), out var parsed))
            {
                afterSeq = parsed;
            }
            else
            {
                throw new DesktopException(DesktopErrorCode.Invalid, "invalid event cursor");
            }

            bool dropped = !string.IsNullOrEmpty(after) && afterSeq < droppedBefore;
            var wanted = new HashSet<string>(eventKinds, StringComparer.Ordinal);
            var matched = new List<DesktopEvent>();
            ulong lastSeq = entries.Count == 0 ? Math.Max(afterSeq, nextSequence - 1) : afterSeq;
            foreach (var (seq, ev) in entries)
            {
                if (seq <= afterSeq) continue;
                lastSeq = seq;
                if (wanted.Contains(ev.Kind!))
                {
                    matched.Add(ev);
                    if (matched.Count == limit) break;
                }
            }
            return new DesktopWaitResponse
            {
                Events = matched,
                Cursor = $"c:{lastSeq}",
                Dropped = dropped ? true : null,
            };
        }
    }
}

/// <summary>Manages <c>ext.system.desktop/v1</c> handles, quotas, and validation over a VM backend.</summary>
public sealed class DesktopManager : IDisposable
{
    private readonly object gate = new();
    private readonly IDesktopVmBackend backend;
    private readonly int maxDesktops;
    private readonly Func<string, string?> hostEnvLookup;
    private readonly Dictionary<string, IDesktopVmInstance> desktops = new(StringComparer.Ordinal);

    public DesktopManager(
        IDesktopVmBackend backend,
        int maxDesktops = 8,
        Func<string, string?>? hostEnvLookup = null)
    {
        this.backend = backend ?? throw new ArgumentNullException(nameof(backend));
        this.maxDesktops = Math.Max(1, maxDesktops);
        this.hostEnvLookup = hostEnvLookup ?? Environment.GetEnvironmentVariable;
    }

    public DesktopCreateResponse Create(DesktopCreateRequest request)
    {
        if (request is null) throw DesktopWire.Invalid("create request is required");
        request.Validate();

        lock (gate)
        {
            if (desktops.Count >= maxDesktops)
                throw new DesktopException(DesktopErrorCode.Limit, "desktop limit reached");
        }

        string handle = Guid.NewGuid().ToString("D").ToLowerInvariant();
        var spec = new DesktopVmSpec(handle, request.Width, request.Height, request.Scale, request.TimeoutMs, backend.GuestOs);
        var instance = backend.CreateVm(spec);
        var response = new DesktopCreateResponse
        {
            Desktop = handle,
            Displays = new List<DesktopDisplayInfo>(instance.Displays),
            Boundary = instance.Boundary,
            Features = instance.Features,
        };
        try
        {
            request.ValidateResponse(response);
        }
        catch
        {
            SafeStop(instance);
            throw;
        }

        lock (gate)
        {
            if (desktops.Count >= maxDesktops)
            {
                SafeStop(instance);
                throw new DesktopException(DesktopErrorCode.Limit, "desktop limit reached");
            }
            desktops[handle] = instance;
        }
        return response;
    }

    public DesktopDescribeResponse Describe(DesktopHandleRequest request)
    {
        if (request is null) throw DesktopWire.Invalid("describe request is required");
        request.Validate();
        var instance = Lookup(request.Desktop!);
        var response = new DesktopDescribeResponse
        {
            Displays = new List<DesktopDisplayInfo>(instance.Displays),
            Features = instance.Features,
            State = instance.State == DesktopState.Running ? "running" : "ended",
        };
        response.Validate();
        return response;
    }

    public DesktopLaunchResponse Launch(DesktopLaunchRequest request)
    {
        if (request is null) throw DesktopWire.Invalid("launch request is required");
        request.Validate();
        var instance = RequireRunning(request.Desktop!);
        var forwarded = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var name in request.Environment!)
        {
            if (hostEnvLookup(name) is { } value)
                forwarded[name] = value;
        }
        var response = instance.Launch(request.Argv!, forwarded, request.TimeoutMs);
        response.Validate();
        return response;
    }

    public DesktopWindowsResponse Windows(DesktopWindowsRequest request)
    {
        if (request is null) throw DesktopWire.Invalid("windows request is required");
        request.Validate();
        var instance = RequireRunning(request.Desktop!);
        var response = new DesktopWindowsResponse { Windows = new List<DesktopWindow>(instance.Windows(request.Limit)) };
        request.ValidateResponse(response);
        return response;
    }

    public DesktopWaitResponse Wait(DesktopWaitRequest request)
    {
        if (request is null) throw DesktopWire.Invalid("wait request is required");
        request.Validate();
        var instance = RequireRunning(request.Desktop!);
        var response = instance.Wait(request.After ?? "", request.Events!, request.Limit, request.TimeoutMs);
        request.ValidateResponse(response);
        return response;
    }

    public DesktopDestroyResponse Destroy(DesktopHandleRequest request)
    {
        if (request is null) throw DesktopWire.Invalid("destroy request is required");
        request.Validate();
        IDesktopVmInstance? instance;
        lock (gate)
        {
            if (!desktops.Remove(request.Desktop!, out instance))
                throw new DesktopException(DesktopErrorCode.Stale, "unknown or destroyed desktop handle");
        }
        try
        {
            instance.Stop();
        }
        finally
        {
            instance.Dispose();
        }
        return new DesktopDestroyResponse();
    }

    public void DestroyAll()
    {
        List<IDesktopVmInstance> active;
        lock (gate)
        {
            active = new List<IDesktopVmInstance>(desktops.Values);
            desktops.Clear();
        }
        foreach (var instance in active) SafeStop(instance);
    }

    public void Dispose() => DestroyAll();

    private IDesktopVmInstance Lookup(string handle)
    {
        lock (gate)
        {
            if (!desktops.TryGetValue(handle, out var instance))
                throw new DesktopException(DesktopErrorCode.Stale, "unknown or destroyed desktop handle");
            return instance;
        }
    }

    private IDesktopVmInstance RequireRunning(string handle)
    {
        var instance = Lookup(handle);
        if (instance.State != DesktopState.Running)
            throw new DesktopException(DesktopErrorCode.Unavailable, "desktop has ended; call destroy to release it");
        return instance;
    }

    private static void SafeStop(IDesktopVmInstance instance)
    {
        try { instance.Stop(); }
        catch { }
        try { instance.Dispose(); }
        catch { }
    }
}
