using System.Text;
using System.Text.Json.Nodes;
using EXT.IO.Guest;
using Webong.Ext.System.Windows;

internal sealed class WindowSession(WindowSurface surface, bool isolatedDesktop = false)
{
    internal const string Contract = "ext.system.surface.session";
    private readonly Dictionary<string, WindowReference> candidates = new(StringComparer.Ordinal);
    private WindowReference? target;
    private string? windowHandle;
    private string? captureHandle;
    private bool retired;

    internal JsonObject Call(string operation, JsonNode? payload, TimeSpan remaining)
    {
        try
        {
            var request = payload as JsonObject ?? throw new ArgumentException("A surface request is required.");
            return operation switch
            {
                "discover" => Discover(request, remaining),
                "bind" => Bind(Handle(request, "window")),
                "describe" => Describe(Resolve(Handle(request, "window"))),
                "capture" => Capture(request, remaining),
                "input" => Input(request, remaining),
                "close" => Close(Handle(request, "window")),
                "ax-observe" or "ax-read" or "ax-set" or "ax-perform" => Accessibility(request),
                _ => throw new RemoteError("unsupported", "Unknown surface session operation.")
            };
        }
        catch (SurfaceException error)
        {
            if (error.Code == SurfaceError.Stale && target is not null) Retire();
            throw new RemoteError(error.Code switch
            {
                SurfaceError.Permission => "denied",
                SurfaceError.Unsupported => "unsupported",
                SurfaceError.Stale => "stale",
                SurfaceError.NotFocused => "not_focused",
                SurfaceError.LimitExceeded => "limit",
                SurfaceError.Timeout => "timeout",
                _ => "unavailable",
            }, error.Message);
        }
        catch (OperationCanceledException) { throw new RemoteError("timeout", "The surface operation timed out."); }
        catch (Exception error) when (error is ArgumentException or FormatException or OverflowException or InvalidOperationException)
        {
            throw new RemoteError("invalid", "Invalid surface session request.");
        }
    }

    private JsonObject Discover(JsonObject request, TimeSpan remaining)
    {
        RequireUnbound();
        int pid = Integer(request, "pid", 1, int.MaxValue);
        int limit = Integer(request, "limit", 1, 256);
        candidates.Clear();
        using var deadline = new CancellationTokenSource(Timeout(remaining, TimeSpan.FromSeconds(5)));
        var windows = new JsonArray();
        foreach (var candidate in surface.ObserveProcessWindows(pid, limit, deadline.Token).Windows)
        {
            var handle = Guid.NewGuid().ToString("D");
            candidates.Add(handle, candidate);
            windows.Add(Window(candidate, handle));
        }
        return new JsonObject { ["windows"] = windows };
    }

    private JsonObject Bind(string handle)
    {
        RequireUnbound();
        if (!candidates.TryGetValue(handle, out var candidate)) throw Stale();
        JsonObject description;
        var boundHandle = Guid.NewGuid().ToString("D");
        try { description = Description(candidate, boundHandle); }
        catch (SurfaceException error) when (error.Code == SurfaceError.Stale)
        {
            candidates.Remove(handle);
            throw;
        }
        target = candidate;
        windowHandle = boundHandle;
        candidates.Clear();
        return description;
    }

    private JsonObject Describe(WindowReference window) => Description(window, windowHandle!);

    private JsonObject Description(WindowReference window, string handle)
    {
        var result = Window(window, handle);
        var foreground = surface.IsForeground(window) ? "available" : "denied";
        result["features"] = new JsonObject
        {
            ["capture"] = surface.CanCapture(window) ? "available" : "denied",
            ["pointer"] = foreground,
            ["keyboard"] = isolatedDesktop ? foreground : "unsupported",
            ["accessibility"] = "unsupported",
            ["input_kinds"] = isolatedDesktop
                ? new JsonArray("pointer-move", "pointer-click", "pointer-drag", "pointer-scroll", "keyboard-text", "keyboard-key")
                : new JsonArray("pointer-click")
        };
        return result;
    }

    private JsonObject Capture(JsonObject request, TimeSpan remaining)
    {
        var handle = Handle(request, "window");
        var pixels = Integer(request, "max_pixels", 1, 268_435_456);
        var bytes = Integer(request, "max_bytes", 1, 16 << 20);
        var timeout = CallTimeout(request, remaining);
        var window = Resolve(handle);
        var image = surface.CaptureAsync(window, new(pixels, bytes, timeout)).GetAwaiter().GetResult();
        captureHandle = Guid.NewGuid().ToString("D");
        return new JsonObject
        {
            ["window"] = handle,
            ["capture"] = captureHandle,
            ["geometry"] = new JsonObject
            {
                ["bounds"] = Bounds(window.Bounds),
                ["pixel_width"] = image.Width, ["pixel_height"] = image.Height,
            },
            ["image"] = new JsonObject
            {
                ["format"] = image.Format, ["width"] = image.Width, ["height"] = image.Height,
                ["data"] = Convert.ToBase64String(image.Data),
            }
        };
    }

    private JsonObject Input(JsonObject request, TimeSpan remaining)
    {
        var handle = Handle(request, "window");
        var capture = Handle(request, "capture");
        var maxRunes = Integer(request, "max_text_runes", 1, 1_000_000);
        var timeout = CallTimeout(request, remaining);
        var input = request["input"]?.AsObject() ?? throw new ArgumentException("Input is required.");
        var parsed = ReadInput(input, maxRunes);
        var window = Resolve(handle);
        if (capture != captureHandle) throw Stale();
        if (!isolatedDesktop && parsed.Kind != "pointer-click")
            throw new RemoteError("unsupported", "This input kind cannot be routed to the selected Windows window.");

        using var deadline = new CancellationTokenSource(timeout);
        switch (parsed.Kind)
        {
            case "pointer-click":
                surface.ClickWindow(window, parsed.Point, parsed.Button, timeout);
                break;
            case "pointer-move":
                surface.Move(window, parsed.Point, deadline.Token);
                break;
            case "pointer-drag":
                surface.Drag(window, parsed.Point, parsed.End, deadline.Token);
                break;
            case "pointer-scroll":
                surface.Scroll(window, parsed.Point, parsed.DeltaX, parsed.DeltaY, deadline.Token);
                break;
            case "keyboard-text":
                surface.TypeText(window, parsed.Text!, new InputOptions(maxRunes, timeout), deadline.Token);
                break;
            case "keyboard-key":
                surface.PressKey(window, parsed.Key!, parsed.Modifiers, deadline.Token);
                break;
            default:
                throw new RemoteError("unsupported", "This input kind cannot be routed to the selected Windows window.");
        }
        return new JsonObject();
    }

    private readonly record struct ParsedInput(
        string Kind,
        SurfacePoint Point,
        SurfacePoint End,
        PointerButton Button,
        int DeltaX,
        int DeltaY,
        string? Text,
        string? Key,
        string[] Modifiers);

    private static ParsedInput ReadInput(JsonObject input, int maxRunes)
    {
        var kind = String(input, "kind");
        SurfacePoint point = default;
        SurfacePoint end = default;
        PointerButton button = default;
        int deltaX = 0, deltaY = 0;
        string? text = null, key = null;
        string[] modifiers = [];
        switch (kind)
        {
            case "pointer-click":
                point = Point(input["point"]);
                button = (input["button"]?.GetValue<string>() ?? "").Trim().ToLowerInvariant() switch
                {
                    "" or "left" => PointerButton.Left,
                    "right" => PointerButton.Right,
                    "middle" => PointerButton.Middle,
                    _ => throw new ArgumentException("Invalid pointer button.")
                };
                break;
            case "pointer-move":
            case "pointer-scroll":
            case "pointer-drag":
                point = Point(input["point"]);
                if (kind == "pointer-drag") end = Point(input["end"]);
                if (kind == "pointer-scroll")
                {
                    if (input["delta_x"] is not null) deltaX = Integer(input, "delta_x", -1_000_000, 1_000_000);
                    if (input["delta_y"] is not null) deltaY = Integer(input, "delta_y", -1_000_000, 1_000_000);
                }
                break;
            case "keyboard-text":
                text = String(input, "text");
                var runes = 0;
                foreach (var rune in text.EnumerateRunes())
                    if (++runes > maxRunes) throw new ArgumentException("Input exceeds the text limit.");
                break;
            case "keyboard-key":
                key = String(input, "key").Trim();
                if (key.Length == 0) throw new ArgumentException("Invalid key.");
                if (input["modifiers"] is { } modNode)
                {
                    var seen = new HashSet<string>(StringComparer.Ordinal);
                    var list = new List<string>();
                    foreach (var value in modNode.AsArray())
                    {
                        var modifier = value?.GetValue<string>().Trim().ToLowerInvariant();
                        if (modifier is not ("command" or "control" or "alt" or "shift") || !seen.Add(modifier))
                            throw new ArgumentException("Invalid key modifier.");
                        list.Add(modifier);
                    }
                    modifiers = list.ToArray();
                }
                break;
            default:
                throw new ArgumentException("Invalid input kind.");
        }
        return new ParsedInput(kind, point, end, button, deltaX, deltaY, text, key, modifiers);
    }

    private JsonObject Close(string handle)
    {
        if (target is null || handle != windowHandle || retired) throw Stale();
        Retire();
        return new JsonObject();
    }

    private static JsonObject Accessibility(JsonObject request)
    {
        _ = Handle(request, "window");
        throw new RemoteError("unsupported", "Windows accessibility is unavailable through this session.");
    }

    private WindowReference Resolve(string handle)
    {
        if (target is null || handle != windowHandle || retired) throw Stale();
        surface.Revalidate(target);
        return target;
    }

    private void RequireUnbound()
    {
        if (target is not null || retired) throw Stale();
    }

    private void Retire()
    {
        retired = true;
        windowHandle = captureHandle = null;
        target = null;
        candidates.Clear();
    }

    private static JsonObject Window(WindowReference window, string handle) => new()
    {
        ["window"] = handle,
        ["id"] = window.Id,
        ["pid"] = window.ProcessId,
        ["bounds"] = Bounds(window.Bounds)
    };

    private static JsonObject Bounds(SurfaceBounds bounds) => new()
    {
        ["x"] = bounds.X, ["y"] = bounds.Y, ["width"] = bounds.Width, ["height"] = bounds.Height
    };

    private static SurfacePoint Point(JsonNode? value)
    {
        var point = value?.AsObject() ?? throw new ArgumentException("A point is required.");
        return new(Integer(point, "x", 0, int.MaxValue), Integer(point, "y", 0, int.MaxValue));
    }

    private static string Handle(JsonObject request, string key)
    {
        var value = String(request, key);
        if (!Guid.TryParseExact(value, "D", out var id) || value != id.ToString("D"))
            throw new ArgumentException("A canonical window session handle is required.");
        return value;
    }

    private static string String(JsonObject request, string key) =>
        request[key]?.GetValue<string>() is { Length: > 0 } value ? value : throw new ArgumentException("A string is required.");

    private static int Integer(JsonObject request, string key, int minimum, int maximum) =>
        request[key]?.GetValue<int>() is int value && value >= minimum && value <= maximum
            ? value : throw new ArgumentException("An integer is outside the accepted range.");

    private static TimeSpan CallTimeout(JsonObject request, TimeSpan remaining) =>
        Timeout(remaining, TimeSpan.FromMilliseconds(Integer(request, "timeout_ms", 1, 30_000)));

    private static TimeSpan Timeout(TimeSpan remaining, TimeSpan requested)
    {
        if (remaining <= TimeSpan.Zero) throw new RemoteError("timeout", "The surface call deadline expired.");
        return remaining < requested ? remaining : requested;
    }

    private static RemoteError Stale() => new("stale", "The handle does not name a live window or capture in this session.");
}
