using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace Webong.Ext.Desktop.Windows;

/// <summary>Stable error codes of <c>ext.system.surface.desktop/v1</c>.</summary>
public enum DesktopErrorCode
{
    Invalid,
    Stale,
    Limit,
    Denied,
    Unsupported,
    Timeout,
    Unavailable,
    Canceled,
}

public sealed class DesktopException : Exception
{
    public DesktopErrorCode ErrorCode { get; }
    public string Code => ErrorCode switch
    {
        DesktopErrorCode.Invalid => "invalid",
        DesktopErrorCode.Stale => "stale",
        DesktopErrorCode.Limit => "limit",
        DesktopErrorCode.Denied => "denied",
        DesktopErrorCode.Unsupported => "unsupported",
        DesktopErrorCode.Timeout => "timeout",
        DesktopErrorCode.Unavailable => "unavailable",
        DesktopErrorCode.Canceled => "canceled",
        _ => "unavailable",
    };

    public DesktopException(DesktopErrorCode code, string message) : base(message) => ErrorCode = code;
}

/// <summary>Wire constants and validators for <c>ext.system.surface.desktop/v1</c>.</summary>
public static class DesktopWire
{
    public const string ContractName = "ext.system.surface.desktop";
    public const string ContractVersion = "v1";
    public const string Protocol = ContractName + "/" + ContractVersion;

    /// <summary>The contracts that the guest inside a desktop's VM serves beside this one.</summary>
    public const string SessionContract = "ext.system.surface.session";
    public const string MediaContract = "ext.system.media";

    public const int MaxPoints = 8192;
    public const double MaxScale = 4;
    public const int MaxDisplays = 16;
    public const long MaxCreateTimeoutMs = 600_000;
    public const long MaxTimeoutMs = 30_000;
    public const int MaxArgs = 256;
    public const int MaxArgBytes = 32_768;
    public const int MaxEnvNames = 256;
    public const int MaxEnvNameBytes = 256;
    public const int MaxWindows = 256;
    public const int MaxEvents = 256;
    public const int MaxRegions = 64;
    public const int MaxCursorBytes = 256;
    public const int MaxProcessStartIdBytes = 256;

    public static readonly string[] Boundaries = ["in-process", "process", "confined", "runtime", "container", "kernel"];
    public static readonly string[] Operations = ["create", "describe", "launch", "windows", "wait", "destroy"];
    public static readonly string[] EventKinds = ["window-opened", "window-closed", "window-moved", "window-focused", "damage"];
    public static readonly string[] States = ["running", "ended"];
    public static readonly HashSet<string> ValidErrorCodes = new(StringComparer.Ordinal)
    {
        "invalid", "stale", "limit", "denied", "unsupported", "timeout", "unavailable", "canceled",
    };

    private static readonly HashSet<string> BoundarySet = new(Boundaries, StringComparer.Ordinal);
    private static readonly HashSet<string> EventKindSet = new(EventKinds, StringComparer.Ordinal);
    private static readonly HashSet<string> StateSet = new(States, StringComparer.Ordinal);
    private static readonly HashSet<string> FeatureStatusSet = new(StringComparer.Ordinal)
    {
        "available", "denied", "unsupported",
    };

    public static readonly JsonSerializerOptions JsonOptions = new()
    {
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull,
    };

    public static void ValidateHandle(string? handle)
    {
        if (handle is null || handle.Length != 36)
            throw Invalid("desktop handle must be a lowercase UUID");
        for (int i = 0; i < 36; i++)
        {
            char c = handle[i];
            if (i is 8 or 13 or 18 or 23)
            {
                if (c != '-') throw Invalid("desktop handle must be a lowercase UUID");
            }
            else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            {
                throw Invalid("desktop handle must be a lowercase UUID");
            }
        }
    }

    public static void ValidateEnvName(string? name)
    {
        if (string.IsNullOrEmpty(name))
            throw Invalid("environment name must not be empty");
        int byteCount = Encoding.UTF8.GetByteCount(name);
        if (byteCount > MaxEnvNameBytes)
            throw Invalid("environment name exceeds byte limit");
        for (int i = 0; i < name.Length; i++)
        {
            char c = name[i];
            bool alpha = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
            bool digit = c >= '0' && c <= '9';
            if (i == 0 ? !alpha : !(alpha || digit))
                throw Invalid("environment name must be a plain identifier without values");
        }
    }

    public static void ValidateTimeout(long ms, long max)
    {
        if (ms < 1 || ms > max)
            throw Invalid("timeout is outside the supported range");
    }

    public static void ValidateDisplays(IReadOnlyList<DesktopDisplayInfo>? displays)
    {
        if (displays is null || displays.Count < 1 || displays.Count > MaxDisplays)
            throw Invalid($"a desktop needs between 1 and {MaxDisplays} displays");
        var seen = new HashSet<string>(StringComparer.Ordinal);
        int primaries = 0;
        foreach (var d in displays)
        {
            if (d is null) throw Invalid("display must not be null");
            d.Validate();
            if (!seen.Add(d.Id!)) throw Invalid("display ids must be unique");
            if (d.Primary) primaries++;
        }
        if (primaries != 1)
            throw Invalid("a desktop must have exactly one primary display");
    }

    public static bool IsKnownBoundary(string? boundary) => boundary is not null && BoundarySet.Contains(boundary);
    public static bool IsKnownEventKind(string? kind) => kind is not null && EventKindSet.Contains(kind);
    public static bool IsKnownState(string? state) => state is not null && StateSet.Contains(state);
    public static bool IsKnownFeatureStatus(string? status) => status is not null && FeatureStatusSet.Contains(status);

    internal static DesktopException Invalid(string message) => new(DesktopErrorCode.Invalid, message);
}

public sealed class DesktopBounds
{
    [JsonPropertyName("x")] public int X { get; set; }
    [JsonPropertyName("y")] public int Y { get; set; }
    [JsonPropertyName("width")] public int Width { get; set; }
    [JsonPropertyName("height")] public int Height { get; set; }

    public DesktopBounds() { }
    public DesktopBounds(int x, int y, int width, int height)
    {
        X = x;
        Y = y;
        Width = width;
        Height = height;
    }

    public void Validate()
    {
        if (Width <= 0 || Height <= 0)
            throw DesktopWire.Invalid("bounds must have positive width and height");
    }
}

public sealed class DesktopDisplayInfo
{
    [JsonPropertyName("id")] public string? Id { get; set; }
    [JsonPropertyName("bounds")] public DesktopBounds? Bounds { get; set; }
    [JsonPropertyName("scale")] public double Scale { get; set; }
    [JsonPropertyName("primary")] public bool Primary { get; set; }

    public void Validate()
    {
        if (string.IsNullOrEmpty(Id) || !double.IsFinite(Scale) || Scale < 0 || Bounds is null)
            throw DesktopWire.Invalid("display requires an id, positive bounds, and non-negative scale");
        Bounds.Validate();
    }
}

public sealed class DesktopFeatures
{
    [JsonPropertyName("capture")] public string? Capture { get; set; }
    [JsonPropertyName("pointer")] public string? Pointer { get; set; }
    [JsonPropertyName("keyboard")] public string? Keyboard { get; set; }
    [JsonPropertyName("accessibility")] public string? Accessibility { get; set; }
    [JsonPropertyName("input_kinds")] public List<string>? InputKinds { get; set; }

    public void Validate()
    {
        if (!DesktopWire.IsKnownFeatureStatus(Capture) ||
            !DesktopWire.IsKnownFeatureStatus(Pointer) ||
            !DesktopWire.IsKnownFeatureStatus(Keyboard) ||
            !DesktopWire.IsKnownFeatureStatus(Accessibility))
        {
            throw DesktopWire.Invalid("feature status is unknown");
        }
        if (InputKinds is null) return;
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var kind in InputKinds)
        {
            if (string.IsNullOrEmpty(kind) || !seen.Add(kind))
                throw DesktopWire.Invalid("duplicate or empty input kind");
            switch (kind)
            {
                case "pointer-move":
                case "pointer-click":
                case "pointer-drag":
                case "pointer-scroll":
                    if (Pointer == "unsupported")
                        throw DesktopWire.Invalid("pointer input kinds require a pointer mechanism");
                    break;
                case "keyboard-text":
                case "keyboard-key":
                    if (Keyboard == "unsupported")
                        throw DesktopWire.Invalid("keyboard input kinds require a keyboard mechanism");
                    break;
                default:
                    throw DesktopWire.Invalid("unknown input kind");
            }
        }
    }
}

public sealed class DesktopCreateRequest
{
    [JsonPropertyName("width")] public int Width { get; set; }
    [JsonPropertyName("height")] public int Height { get; set; }
    [JsonPropertyName("scale")] public double Scale { get; set; }
    [JsonPropertyName("timeout_ms")] public long TimeoutMs { get; set; }

    public void Validate()
    {
        if (Width < 1 || Width > DesktopWire.MaxPoints || Height < 1 || Height > DesktopWire.MaxPoints)
            throw DesktopWire.Invalid("desktop size is outside the supported range");
        if (!double.IsFinite(Scale) || Scale < 1 || Scale > DesktopWire.MaxScale)
            throw DesktopWire.Invalid("desktop scale is outside the supported range");
        DesktopWire.ValidateTimeout(TimeoutMs, DesktopWire.MaxCreateTimeoutMs);
    }

    public void ValidateResponse(DesktopCreateResponse response)
    {
        Validate();
        if (response is null) throw DesktopWire.Invalid("create response is required");
        DesktopWire.ValidateHandle(response.Desktop);
        if (!DesktopWire.IsKnownBoundary(response.Boundary))
            throw DesktopWire.Invalid("desktop boundary is unknown");
        DesktopWire.ValidateDisplays(response.Displays);
        if (response.Features is null) throw DesktopWire.Invalid("features are required");
        response.Features.Validate();
    }
}

public sealed class DesktopCreateResponse
{
    [JsonPropertyName("desktop")] public string? Desktop { get; set; }
    [JsonPropertyName("displays")] public List<DesktopDisplayInfo>? Displays { get; set; }
    [JsonPropertyName("boundary")] public string? Boundary { get; set; }
    [JsonPropertyName("features")] public DesktopFeatures? Features { get; set; }
}

public sealed class DesktopHandleRequest
{
    [JsonPropertyName("desktop")] public string? Desktop { get; set; }

    public void Validate() => DesktopWire.ValidateHandle(Desktop);
}

public enum DesktopState
{
    Running,
    Ended,
}

public sealed class DesktopDescribeResponse
{
    [JsonPropertyName("displays")] public List<DesktopDisplayInfo>? Displays { get; set; }
    [JsonPropertyName("features")] public DesktopFeatures? Features { get; set; }
    [JsonPropertyName("state")] public string? State { get; set; }

    public void Validate()
    {
        if (!DesktopWire.IsKnownState(State))
            throw DesktopWire.Invalid("desktop state is unknown");
        DesktopWire.ValidateDisplays(Displays);
        if (Features is null) throw DesktopWire.Invalid("features are required");
        Features.Validate();
    }
}

public sealed class DesktopLaunchRequest
{
    [JsonPropertyName("desktop")] public string? Desktop { get; set; }
    [JsonPropertyName("argv")] public List<string>? Argv { get; set; }
    [JsonPropertyName("environment")] public List<string>? Environment { get; set; }
    [JsonPropertyName("timeout_ms")] public long TimeoutMs { get; set; }

    public void Validate()
    {
        DesktopWire.ValidateHandle(Desktop);
        if (Argv is null || Argv.Count < 1 || Argv.Count > DesktopWire.MaxArgs || string.IsNullOrEmpty(Argv[0]))
            throw DesktopWire.Invalid("launch needs a program and bounded arguments");
        foreach (var arg in Argv)
        {
            if (arg is null || Encoding.UTF8.GetByteCount(arg) > DesktopWire.MaxArgBytes || arg.IndexOf('\0') >= 0)
                throw DesktopWire.Invalid("launch argument is too long or holds a NUL");
        }
        if (Environment is null || Environment.Count > DesktopWire.MaxEnvNames)
            throw DesktopWire.Invalid("launch environment must be a bounded list of names");
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var name in Environment)
        {
            DesktopWire.ValidateEnvName(name);
            if (!seen.Add(name))
                throw DesktopWire.Invalid("launch environment names must be unique");
        }
        DesktopWire.ValidateTimeout(TimeoutMs, DesktopWire.MaxTimeoutMs);
    }
}

public sealed class DesktopLaunchResponse
{
    [JsonPropertyName("pid")] public long Pid { get; set; }
    [JsonPropertyName("process_start_id")] public string? ProcessStartId { get; set; }

    public void Validate()
    {
        if (Pid < 1 || Pid > int.MaxValue)
            throw DesktopWire.Invalid("launched process needs a valid PID");
        if (string.IsNullOrEmpty(ProcessStartId) || Encoding.UTF8.GetByteCount(ProcessStartId) > DesktopWire.MaxProcessStartIdBytes)
            throw DesktopWire.Invalid("launched process needs a bounded process start ID");
    }
}

public sealed class DesktopWindowsRequest
{
    [JsonPropertyName("desktop")] public string? Desktop { get; set; }
    [JsonPropertyName("limit")] public int Limit { get; set; }

    public void Validate()
    {
        DesktopWire.ValidateHandle(Desktop);
        if (Limit < 1 || Limit > DesktopWire.MaxWindows)
            throw DesktopWire.Invalid("windows limit is outside the supported range");
    }

    public void ValidateResponse(DesktopWindowsResponse response)
    {
        Validate();
        if (response?.Windows is null || response.Windows.Count > Limit)
            throw DesktopWire.Invalid("windows must return a bounded array");
        var handles = new HashSet<string>(StringComparer.Ordinal);
        var ids = new HashSet<string>(StringComparer.Ordinal);
        foreach (var w in response.Windows)
        {
            if (w is null) throw DesktopWire.Invalid("window must not be null");
            w.Validate();
            if (!handles.Add(w.Window!) || !ids.Add(w.Id!))
                throw DesktopWire.Invalid("desktop windows must be unique");
        }
    }
}

public sealed class DesktopWindow
{
    [JsonPropertyName("window")] public string? Window { get; set; }
    [JsonPropertyName("id")] public string? Id { get; set; }
    [JsonPropertyName("pid")] public long Pid { get; set; }
    [JsonPropertyName("process_start_id")] public string? ProcessStartId { get; set; }
    [JsonPropertyName("bounds")] public DesktopBounds? Bounds { get; set; }
    [JsonPropertyName("on_screen")] public bool OnScreen { get; set; }

    public void Validate()
    {
        DesktopWire.ValidateHandle(Window);
        if (string.IsNullOrEmpty(Id) || !Id.StartsWith("window:", StringComparison.Ordinal) || Id.Length == "window:".Length)
            throw DesktopWire.Invalid("a desktop window needs an observation ID");
        if (Pid < 1 || Pid > int.MaxValue)
            throw DesktopWire.Invalid("a desktop window needs a valid PID");
        if (ProcessStartId is not null && Encoding.UTF8.GetByteCount(ProcessStartId) > DesktopWire.MaxProcessStartIdBytes)
            throw DesktopWire.Invalid("a desktop window process start ID exceeds limit");
        if (Bounds is null) throw DesktopWire.Invalid("a desktop window requires bounds");
        Bounds.Validate();
    }
}

public sealed class DesktopWindowsResponse
{
    [JsonPropertyName("windows")] public List<DesktopWindow>? Windows { get; set; }
}

public sealed class DesktopWaitRequest
{
    [JsonPropertyName("desktop")] public string? Desktop { get; set; }
    [JsonPropertyName("after")] public string? After { get; set; }
    [JsonPropertyName("events")] public List<string>? Events { get; set; }
    [JsonPropertyName("limit")] public int Limit { get; set; }
    [JsonPropertyName("timeout_ms")] public long TimeoutMs { get; set; }

    public void Validate()
    {
        DesktopWire.ValidateHandle(Desktop);
        if (After is not null && Encoding.UTF8.GetByteCount(After) > DesktopWire.MaxCursorBytes)
            throw DesktopWire.Invalid("wait cursor is too long");
        if (Events is null || Events.Count < 1)
            throw DesktopWire.Invalid("wait needs the event kinds it wants");
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var kind in Events)
        {
            if (!DesktopWire.IsKnownEventKind(kind) || !seen.Add(kind))
                throw DesktopWire.Invalid("wait event kinds must be known and unique");
        }
        if (Limit < 1 || Limit > DesktopWire.MaxEvents)
            throw DesktopWire.Invalid("wait limit is outside the supported range");
        DesktopWire.ValidateTimeout(TimeoutMs, DesktopWire.MaxTimeoutMs);
    }

    public void ValidateResponse(DesktopWaitResponse response)
    {
        Validate();
        if (response is null || string.IsNullOrEmpty(response.Cursor) || Encoding.UTF8.GetByteCount(response.Cursor) > DesktopWire.MaxCursorBytes)
            throw DesktopWire.Invalid("wait must return a bounded cursor");
        if (response.Events is null || response.Events.Count > Limit)
            throw DesktopWire.Invalid("wait must return a bounded event array");
        var requested = new HashSet<string>(Events!, StringComparer.Ordinal);
        foreach (var ev in response.Events)
        {
            if (ev is null) throw DesktopWire.Invalid("event must not be null");
            ev.Validate();
            if (!requested.Contains(ev.Kind!))
                throw DesktopWire.Invalid("wait returned an unrequested event kind");
        }
    }
}

public sealed class DesktopEvent
{
    [JsonPropertyName("kind")] public string? Kind { get; set; }
    [JsonPropertyName("window")] public string? Window { get; set; }
    [JsonPropertyName("bounds")] public DesktopBounds? Bounds { get; set; }
    [JsonPropertyName("regions")] public List<DesktopBounds>? Regions { get; set; }

    public void Validate()
    {
        switch (Kind)
        {
            case "window-opened":
            case "window-moved":
                if (Bounds is null) throw DesktopWire.Invalid($"{Kind} needs the window's bounds");
                Bounds.Validate();
                break;
            case "window-closed":
            case "window-focused":
                if (Bounds is not null) throw DesktopWire.Invalid($"{Kind} carries no bounds");
                break;
            case "damage":
                if (!string.IsNullOrEmpty(Window) || Bounds is not null ||
                    Regions is null || Regions.Count < 1 || Regions.Count > DesktopWire.MaxRegions)
                {
                    throw DesktopWire.Invalid("damage carries only a bounded list of regions");
                }
                foreach (var r in Regions)
                {
                    if (r is null) throw DesktopWire.Invalid("damage region must not be null");
                    r.Validate();
                }
                return;
            default:
                throw DesktopWire.Invalid("event kind is unknown");
        }
        if (Regions is { Count: > 0 })
            throw DesktopWire.Invalid($"{Kind} carries no regions");
        DesktopWire.ValidateHandle(Window);
    }
}

public sealed class DesktopWaitResponse
{
    [JsonPropertyName("events")] public List<DesktopEvent>? Events { get; set; }
    [JsonPropertyName("cursor")] public string? Cursor { get; set; }
    [JsonPropertyName("dropped")] public bool? Dropped { get; set; }
}

public sealed class DesktopDestroyResponse { }
