using System.Text.Json.Nodes;
using EXT.IO.Guest;
using Webong.Ext.System.Windows;

/// <summary>
/// What crosses between .NET, the ledger and the engine, and a session on what the desktop lists. The rules
/// themselves are tested in C.
/// </summary>
internal static class UserDesktopFixture
{
    private static JsonObject Features() => WindowSession.Features("available", "available", isolatedDesktop: false);

    internal static void Run()
    {
        if (string.IsNullOrEmpty(Environment.GetEnvironmentVariable("EXT_HOST_LIBRARY")))
        {
            Console.WriteLine("SKIP the user's desktop requires EXT_HOST_LIBRARY");
            return;
        }
        var native = new FakeWindow();
        var surface = new WindowSurface(native);
        string state = "complete";
        string windows = Record(surface.ObserveWindow(42));
        using var desktop = new UserDesktop(Features, _ =>
            $$$"""{"displays":[{"id":"display:1","bounds":{"x":0,"y":0,"width":800,"height":600},"primary":true}],"windows":[{{{windows}}}],"focused":"{{{surface.ObserveWindow(42).Id}}}","display_status":{"state":"complete"},"window_status":{"state":"{{{state}}}","detail":"no screen"}}""");

        state = "unsupported";
        Check(Refused("unsupported", desktop, "attach") == "no screen", "the ledger's reason comes through");
        state = "permission-denied";
        Refused("denied", desktop, "attach");
        state = "complete";
        var attached = Ask(desktop, "attach");
        Check(attached["features"]!["pointer"]!.GetValue<string>() == "available" && attached["boundary"] is null, "features and no boundary");
        var name = attached["desktop"]!.GetValue<string>();
        JsonObject Listing() => new() { ["desktop"] = name, ["limit"] = 9 };
        var listed = Ask(desktop, "windows", Listing())["windows"]!.AsArray().Single()!;
        Check(listed["process_start_id"]!.GetValue<string>() == "1001" && listed["note"] is null, "a window's record");
        var handle = listed["window"]!.GetValue<string>();
        Check(desktop.WindowId(handle) == surface.ObserveWindow(42).Id && desktop.WindowId(name) is null, "the ID behind a handle");
        Refused("unsupported", desktop, "create", new JsonObject { ["width"] = 1, ["height"] = 1, ["scale"] = 1, ["timeout_ms"] = 1 });

        // A session binds what the desktop lists, under the same handle and as often as it needs to.
        var session = new WindowSession(surface, listed: desktop.WindowId);
        var request = SessionFixture.Request(handle);
        Stale(session, "describe", request);
        Check(Do(session, "bind", request)["window"]!.GetValue<string>() == handle, "a listed window keeps its handle");
        var capture = Do(session, "capture", SessionFixture.CaptureRequest(handle))["capture"]!.GetValue<string>();
        Do(session, "bind", request);
        Do(session, "input", SessionFixture.InputRequest(handle, capture));
        Check(native.ButtonMessages.Count == 2, "a capture outlives binding the same window again");

        windows += "," + Record(surface.ObserveWindow(43));
        var said = Ask(desktop, "wait", new JsonObject
        {
            ["desktop"] = name, ["events"] = new JsonArray("window-opened"), ["limit"] = 9, ["timeout_ms"] = 1_000,
        })["events"]!.AsArray().Single()!;
        var second = SessionFixture.Request(said["window"]!.GetValue<string>());
        Do(session, "bind", second);
        Do(session, "describe", request);
        Do(session, "close", second);
        Stale(session, "describe", second);
        Do(session, "bind", second);

        native.Window = native.Window with { Bounds = native.Window.Bounds with { X = 10 } };
        Stale(session, "describe", request);
        native.Window = native.Window with { Bounds = native.Window.Bounds with { X = -20 } };
        Stale(session, "describe", request);
        Do(session, "bind", request);
        Stale(session, "input", SessionFixture.InputRequest(handle, capture));

        // The desktop's windows and a discovered one don't get in each other's way.
        var found = Do(session, "discover", new JsonObject { ["pid"] = 101, ["limit"] = 1 })["windows"]![0]!;
        var chosen = Do(session, "bind", SessionFixture.Request(found["window"]!.GetValue<string>()))["window"]!.GetValue<string>();
        Do(session, "describe", request);

        Ask(desktop, "detach", new JsonObject { ["desktop"] = name });
        Refused("stale", desktop, "windows", Listing());
        Stale(session, "describe", request);
        Stale(session, "bind", request);
        Do(session, "describe", SessionFixture.Request(chosen));

        windows = "nonsense";
        Refused("unavailable", desktop, "attach");
        Console.WriteLine("PASS the user's desktop, and a session on the windows it lists");
    }

    private static string Record(WindowReference window) => new JsonObject
    {
        ["id"] = window.Id, ["pid"] = window.ProcessId, ["process_start_id"] = window.ProcessStartId,
        ["bounds"] = new JsonObject
        {
            ["x"] = window.Bounds.X, ["y"] = window.Bounds.Y, ["width"] = window.Bounds.Width, ["height"] = window.Bounds.Height,
        },
        ["on_screen"] = true, ["note"] = "not the contract's",
    }.ToJsonString();

    /// <summary>Follows a window of the fixture on the real desktop, and works in it through a session.</summary>
    internal static void RunNative(NativeFixture.FixtureWindows fixture, nint window)
    {
        if (string.IsNullOrEmpty(Environment.GetEnvironmentVariable("EXT_HOST_LIBRARY")) ||
            string.IsNullOrEmpty(Environment.GetEnvironmentVariable("EXT_LEDGER_LIBRARY")))
        {
            Console.WriteLine("SKIP the real desktop requires EXT_HOST_LIBRARY and EXT_LEDGER_LIBRARY");
            return;
        }
        using var desktop = new UserDesktop(Features);
        var session = new WindowSession(new WindowSurface(), listed: desktop.WindowId);
        Follow(fixture, window, (operation, request) => Ask(desktop, operation, request), (operation, request) => Do(session, operation, request));
        Console.WriteLine("PASS a window followed on the real desktop");
    }

    /// <summary>The same through any caller of the desktop contract, and of the session contract when there is one. It leaves the window moved and on the screen.</summary>
    internal static void Follow(NativeFixture.FixtureWindows fixture, nint window,
        Func<string, JsonObject, JsonObject> ask, Func<string, JsonObject, JsonObject>? session = null)
    {
        var target = new WindowSurface().ObserveWindow(window);
        var name = ask("attach", [])["desktop"]!.GetValue<string>();
        JsonNode Record() => ask("windows", new JsonObject { ["desktop"] = name, ["limit"] = 256 })["windows"]!.AsArray()
            .Single(record => record!["id"]!.GetValue<string>() == target.Id)!;
        var record = Record();
        var handle = record["window"]!.GetValue<string>();
        Check(record["bounds"]!["x"]!.GetValue<int>() == target.Bounds.X && record["bounds"]!["width"]!.GetValue<int>() == target.Bounds.Width &&
            record["process_start_id"]!.GetValue<string>() == target.ProcessStartId && record["on_screen"]!.GetValue<bool>(),
            "the ledger and the surface library see the same window: " + record.ToJsonString());

        var cursor = "";
        JsonNode Next(string kind)
        {
            for (int i = 0; i < 20; i++)
            {
                var said = ask("wait", new JsonObject
                {
                    ["desktop"] = name, ["after"] = cursor, ["events"] = new JsonArray(kind), ["limit"] = 1, ["timeout_ms"] = 4_000,
                });
                cursor = said["cursor"]!.GetValue<string>();
                if (said["events"]!.AsArray().FirstOrDefault(one => one!["window"]!.GetValue<string>() == handle) is { } found) return found;
            }
            throw new Exception("no " + kind);
        }

        var request = SessionFixture.Request(handle);
        session?.Invoke("bind", request);
        Check(fixture.Move(window), "could not move the window");
        Check(Next("window-moved")["bounds"]!["x"]!.GetValue<int>() == 60, "where it moved to");
        if (session is not null)
        {
            session("bind", request);
            var shot = SessionFixture.CaptureRequest(handle, 2_000_000);
            shot["max_bytes"] = 1 << 20;
            Check(session("capture", shot)["image"]!["width"]!.GetValue<int>() == 220, "a listed window is captured");
        }

        Check(fixture.Minimize(window, true), "could not minimize the window");
        Until(() => !Record()["on_screen"]!.GetValue<bool>(), "the minimized window is hidden");
        Check(fixture.Minimize(window, false), "could not restore the window");
        Until(() => Record()["on_screen"]!.GetValue<bool>(), "the restored window is back");
        Check(Record()["window"]!.GetValue<string>() == handle, "it kept its handle");
        ask("detach", new JsonObject { ["desktop"] = name });
    }

    private static void Until(Func<bool> done, string what) =>
        Check(SpinWait.SpinUntil(() => { Thread.Sleep(50); return done(); }, TimeSpan.FromSeconds(5)), what);

    private static JsonObject Ask(UserDesktop desktop, string operation, JsonObject? request = null) =>
        JsonNode.Parse(desktop.Call(operation, (request ?? []).ToJsonString(), 5_000))!.AsObject();

    private static JsonObject Do(WindowSession session, string operation, JsonObject request) =>
        session.Call(operation, request, TimeSpan.FromSeconds(5));

    private static string Refused(string code, UserDesktop desktop, string operation, JsonObject? request = null)
    {
        try { Ask(desktop, operation, request); }
        catch (UserDesktopException error) when (error.Code == code) { return error.Message; }
        throw new Exception($"Expected {operation} to return {code}.");
    }

    private static void Stale(WindowSession session, string operation, JsonObject request)
    {
        try { Do(session, operation, request); }
        catch (RemoteError error) when (error.Code == "stale") { return; }
        throw new Exception($"Expected {operation} to return stale.");
    }

    private static void Check(bool ok, string what)
    {
        if (!ok) throw new Exception(what);
    }
}
