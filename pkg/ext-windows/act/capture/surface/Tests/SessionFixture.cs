using System.Text.Json.Nodes;
using ExtIO.Plugin;
using Webong.Ext.System.Windows;

internal static class SessionFixture
{
    private static readonly TimeSpan Deadline = TimeSpan.FromSeconds(5);

    internal static void Run()
    {
        var native = new FakeWindow();
        var surface = new WindowSurface(native);
        var session = new WindowSession(surface);
        using var fixtureFile = File.OpenRead(Path.Combine(AppContext.BaseDirectory, "session.json"));
        var fixture = JsonNode.Parse(fixtureFile)!.AsObject();
        Check(fixture["protocol"]!.GetValue<string>() == WindowSession.Contract + "/v1", "shared protocol");
        foreach (var test in fixture["requests"]!.AsArray())
        {
            string op = test!["operation"]!.GetValue<string>();
            if (op.StartsWith("ax-", StringComparison.Ordinal) || test["code"] is null) continue;
            Reject(test["code"]!.GetValue<string>(), session, op, test["request"]!.AsObject());
        }

        var discover = new JsonObject { ["pid"] = 101, ["limit"] = 2 };
        var windows = Call(session, "discover", discover)["windows"]!.AsArray();
        Check(windows.Count == 2 && windows.All(window => window!["pid"]!.GetValue<int>() == 101),
            "discovery only returned the requested process's windows");
        var expired = PackagePeerFixture.Request(windows[0]!["window"]!.GetValue<string>());
        windows = Call(session, "discover", discover)["windows"]!.AsArray();
        Reject("stale", session, "bind", expired);

        var candidate = PackagePeerFixture.Request(windows[0]!["window"]!.GetValue<string>());
        var other = new WindowSession(surface);
        Reject("stale", other, "bind", candidate);
        var bound = Call(session, "bind", candidate);
        var handle = bound["window"]!.GetValue<string>();
        var request = PackagePeerFixture.Request(handle);
        Check(handle != candidate["window"]!.GetValue<string>() &&
            bound["features"]?["input_kinds"]?[0]?.GetValue<string>() == "pointer-click" &&
            bound["features"]?["keyboard"]?.GetValue<string>() == "unsupported",
            "binding returned a new handle and exact input capability");
        Reject("stale", session, "describe", candidate);
        Reject("stale", other, "describe", request);

        var capture = PackagePeerFixture.CaptureRequest(handle);
        Reject("limit", session, "capture", PackagePeerFixture.CaptureRequest(handle, 1));
        native.DenyCapture = true;
        Check(Call(session, "describe", request)["features"]?["capture"]?.GetValue<string>() == "denied",
            "description reflects display capture denial");
        Reject("denied", session, "capture", capture);
        native.DenyCapture = false;
        var first = Call(session, "capture", capture);
        var second = Call(session, "capture", capture);
        var receipt = second["capture"]!.GetValue<string>();
        Check(second["geometry"]?["pixel_width"]?.GetValue<int>() == 10 &&
            second["image"]?["width"]?.GetValue<int>() == 10 &&
            Convert.FromBase64String(second["image"]!["data"]!.GetValue<string>()).AsSpan(0, 8)
                .SequenceEqual(new byte[] { 137, 80, 78, 71, 13, 10, 26, 10 }), "capture receipt contains matching PNG geometry");
        Reject("stale", session, "input", PackagePeerFixture.InputRequest(handle, first["capture"]!.GetValue<string>()));
        var input = PackagePeerFixture.InputRequest(handle, receipt);
        Reject("unsupported", session, "input", PackagePeerFixture.InputRequest(handle, receipt,
            new JsonObject { ["kind"] = "keyboard-text", ["text"] = "Ext" }));
        Reject("unsupported", session, "ax-observe", request);
        native.Focus = 43;
        Reject("not_focused", session, "input", input);
        Check(native.ButtonMessages.Count == 0, "unfocused click received no button messages");

        native.Focus = 42;
        native.AfterWindowPress = () => native.Focus = 43;
        Call(session, "input", input);
        Check(native.ButtonMessages.Count == 2 &&
            native.ButtonMessages[0] == (42, new SurfacePoint(3, 4), PointerButton.Left, true) &&
            native.ButtonMessages[1] == (42, new SurfacePoint(3, 4), PointerButton.Left, false) &&
            native.Events.Count == 0, "focus change kept both button messages in the selected window");

        native.Focus = 42;
        native.PressError = SurfaceError.Timeout;
        Reject("timeout", session, "input", input);
        Check(native.ButtonMessages.Count == 4 && !native.ButtonMessages[3].Down &&
            native.ButtonMessages[3].Window == 42, "uncertain press also attempts release on the original target");

        native.Window = native.Window with { Bounds = native.Window.Bounds with { X = 10 } };
        Reject("stale", session, "input", input);
        native.Window = native.Window with { Bounds = native.Window.Bounds with { X = -20 } };
        Reject("stale", session, "describe", request);

        var changed = new WindowSession(surface);
        var pick = DiscoverFirst(changed);
        native.Window = native.Window with { ProcessStart = 1002 };
        Reject("stale", changed, "bind", pick);

        var ended = new WindowSession(surface);
        var live = PackagePeerFixture.Request(Call(ended, "bind", DiscoverFirst(ended))["window"]!.GetValue<string>());
        Call(ended, "close", live);
        Check(surface.ObserveWindow(42).ProcessStartId == "1002", "close detached without terminating target");
        Reject("stale", ended, "describe", live);
        Reject("stale", ended, "discover", discover);

        var closed = new WindowSession(surface);
        var closing = PackagePeerFixture.Request(Call(closed, "bind", DiscoverFirst(closed))["window"]!.GetValue<string>());
        native.Gone = true;
        Reject("stale", closed, "describe", closing);
        Console.WriteLine("PASS Windows session contract, handle scope, bounded capture, target-only clicks and cleanup");
    }

    private static JsonObject DiscoverFirst(WindowSession session) =>
        PackagePeerFixture.Request(Call(session, "discover", new JsonObject { ["pid"] = 101, ["limit"] = 1 })["windows"]!
            .AsArray()[0]!["window"]!.GetValue<string>());

    private static JsonObject Call(WindowSession session, string operation, JsonObject request) =>
        session.Call(operation, request, Deadline);

    private static void Reject(string code, WindowSession session, string operation, JsonObject request)
    {
        try { Call(session, operation, request); }
        catch (RemoteError error) when (error.Code == code) { return; }
        throw new Exception($"Expected {operation} to return {code}.");
    }

    private static void Check(bool ok, string description)
    {
        if (!ok) throw new Exception(description);
    }
}
