using System.Text.Json;
using Webong.Ext.System.Windows;

internal static class DisplayPointerChecks
{
    internal static async Task Run()
    {
        using var fixtures = JsonDocument.Parse(File.ReadAllText(Path.Combine(AppContext.BaseDirectory, "pointer-cases.json")));
        foreach (var test in fixtures.RootElement.GetProperty("points").EnumerateArray())
        {
            var native = new FakeDisplay();
            using var session = new DisplayPointer(native).OpenSession(native.Selected, TimeSpan.FromSeconds(30));
            bool accepted = true;
            try { session.Move(new(test.GetProperty("x").GetInt32(), test.GetProperty("y").GetInt32())); }
            catch (ArgumentOutOfRangeException) { accepted = false; }
            Check(accepted == test.GetProperty("valid").GetBoolean(), test.GetProperty("name").GetString()!);
            if (!accepted) Check(native.Positions.Count == 0, "invalid point did not move the pointer");
        }
        foreach (var test in fixtures.RootElement.GetProperty("scroll").EnumerateArray())
        {
            var native = new FakeDisplay();
            using var session = new DisplayPointer(native).OpenSession(native.Selected, TimeSpan.FromSeconds(30));
            bool accepted = true;
            try { session.Scroll(new(1, 2), 0, test.GetProperty("value").GetInt32()); }
            catch (ArgumentOutOfRangeException) { accepted = false; }
            Check(accepted == test.GetProperty("valid").GetBoolean(), "shared scroll bound");
        }
        var denied = new FakeDisplay { Allowed = false };
        Expect(() => new DisplayPointer(denied).OpenSession(denied.Selected, TimeSpan.FromSeconds(30)), SurfaceError.Permission);
        Check(denied.Positions.Count == 0 && denied.Events.Count == 0, "denial sent nothing");
        var events = new FakeDisplay();
        var pointer = new DisplayPointer(events);
        using (var cancel = new CancellationTokenSource())
        using (var session = pointer.OpenSession(events.Selected, TimeSpan.FromSeconds(30), cancel.Token))
        {
            Expect(() => pointer.OpenSession(events.Control, TimeSpan.FromSeconds(30)), SurfaceError.InputBusy);
            var window = new WindowSurface(new FakeWindow());
            Expect(() => window.OpenPointerSession(window.ObserveWindow(42)), SurfaceError.InputBusy);
            session.Down(new(1, 2)); session.Move(new(20, 30));
            Check(events.Cursor == new SurfacePoint(-80, 80), "coordinates bind only the selected display");
            int positions = events.Positions.Count;
            cancel.Cancel(); await session.Completion.WaitAsync(TimeSpan.FromSeconds(5));
            Check(session.IsClosed && !events.IsDown(1) && events.Positions.Count == positions, "cancellation releases without moving");
            try { session.Move(new(0, 0)); throw new Exception("closed session accepted input"); } catch (ObjectDisposedException) { }
        }
        var oldWindow = new WindowSurface(new FakeWindow());
        using (var held = oldWindow.OpenPointerSession(oldWindow.ObserveWindow(42)))
            Expect(() => pointer.OpenSession(events.Selected, TimeSpan.FromSeconds(30)), SurfaceError.InputBusy);
        foreach (bool change in new[] { false, true })
        {
            var native = new FakeDisplay();
            using var session = new DisplayPointer(native).OpenSession(native.Selected, change ? TimeSpan.FromSeconds(30) : TimeSpan.FromMilliseconds(50));
            session.Down(new(1, 2));
            if (change) native.Selected = native.Selected with { X = -90 };
            await session.Completion.WaitAsync(TimeSpan.FromSeconds(5));
            Check(session.IsClosed && !native.IsDown(1) && native.Events.Last().IsRelease, "expiry or topology change releases held input");
        }
        var failing = new FakeDisplay();
        var failed = new DisplayPointer(failing).OpenSession(failing.Selected, TimeSpan.FromSeconds(30));
        failed.Down(new(1, 2)); failing.RefuseRelease = true;
        Expect(failed.Dispose, SurfaceError.Permission);
        Check(failed.IsClosed, "cleanup failure stops the session");
        try { await failed.Completion; throw new Exception("cleanup failure was hidden"); } catch (SurfaceException) { }
        Console.WriteLine("PASS display-scoped pointer: shared bounds, ownership, denial, expiry, cancellation, topology, cleanup failure");
    }
    private static void Check(bool value, string message) { if (!value) throw new Exception(message); }
    private static void Expect(Action action, SurfaceError expected)
    {
        try { action(); } catch (SurfaceException error) when (error.Code == expected) { return; }
        throw new Exception($"Expected {expected}");
    }
}

internal sealed class FakeDisplay : IDisplayPointerNative
{
    internal PointerDisplay Selected = new("selected", -100, 50, 100, 50);
    internal PointerDisplay Control = new("control", 0, 0, 200, 200);
    internal bool Allowed = true, RefuseRelease;
    internal SurfacePoint Cursor;
    internal readonly List<SurfacePoint> Positions = [];
    internal readonly List<NativeInput> Events = [];
    readonly HashSet<ushort> pressed = [];
    public PointerDisplay[] Displays() => [Selected, Control];
    public bool InputAllowed() => Allowed;
    public void MoveCursor(SurfacePoint point) { Cursor = point; Positions.Add(point); }
    public bool CursorAt(SurfacePoint point) => Cursor == point;
    public bool IsDown(ushort key) => pressed.Contains(key);
    public int Send(NativeInput[] events)
    {
        foreach (var input in events)
        {
            if (input.IsRelease && RefuseRelease) return 0;
            foreach (var (key, down, up) in new (ushort, uint, uint)[] { (1, 2, 4), (2, 8, 16), (4, 32, 64) })
            {
                if ((input.MouseFlags & down) != 0) pressed.Add(key);
                if ((input.MouseFlags & up) != 0) pressed.Remove(key);
            }
            Events.Add(input);
        }
        return events.Length;
    }
}
