using System.Runtime.InteropServices;
using Webong.Ext.System.Windows;

internal static class DisplayPointerNativeFixture
{
    internal static async Task Run(bool required)
    {
        if (!Environment.UserInteractive)
        {
            if (required) throw new Exception("The pointer fixture requires an interactive desktop.");
            Console.WriteLine("SKIP native display pointer: no interactive desktop");
            return;
        }
        using var fixture = new NativeFixture.FixtureWindows(receivePointer: true);
        var (first, second, _) = await fixture.Ready.WaitAsync(TimeSpan.FromSeconds(5));
        if (first == 0 || second == 0) throw new Exception("Pointer fixture windows were not created.");
        var pointer = new DisplayPointer();
        var displays = pointer.Displays();
        var selected = new WindowSurface().ObserveWindow(first);
        var display = displays.First(d => selected.Bounds.X + 100 >= d.X && selected.Bounds.Y + 100 >= d.Y
            && selected.Bounds.X + 140 < d.X + d.Width && selected.Bounds.Y + 110 < d.Y + d.Height);
        await DeniedDesktop(display);
        var controlDisplay = displays.FirstOrDefault(d => d.Id != display.Id);
        if (controlDisplay is not null && !fixture.Invoke(() => MoveWindow(second, controlDisplay.X + 20, controlDisplay.Y + 20, 200, 140, true)))
            throw new Exception("Could not place the control on the second display.");
        using var observed = new MouseObserver(fixture, first, second);
        GetCursorPos(out var original);
        var foreground = GetForegroundWindow();
        try
        {
            if (!fixture.Focus(first, second))
            {
                if (required) throw new Exception("Windows did not admit foreground input to the pointer fixture.");
                Console.WriteLine("SKIP native display pointer: foreground input denied");
                return;
            }
            var start = new SurfacePoint(selected.Bounds.X + 100 - display.X, selected.Bounds.Y + 100 - display.Y);
            var end = start with { X = start.X + 40, Y = start.Y + 10 };
            // A modified snapshot cannot authorize any input.
            try { using var invalid = pointer.OpenSession(display with { Width = display.Width - 1 }, TimeSpan.FromSeconds(5)); throw new Exception("Stale display admitted input."); }
            catch (SurfaceException error) when (error.Code == SurfaceError.Stale) { }
            using (var session = pointer.OpenSession(display, TimeSpan.FromSeconds(10)))
            {
                session.Down(start);
                await Wait(() => observed.Down >= 1 && GetAsyncKeyState(1) < 0, diagnostic: () =>
                {
                    GetCursorPos(out var cursor);
                    return $"down={observed.Down}, up={observed.Up}, control={observed.Control}, held={GetAsyncKeyState(1) < 0}, closed={session.IsClosed}, cursor={cursor}, bounds={selected.Bounds}, targetHit={WindowFromPoint(cursor) == first}, foreground={GetForegroundWindow() == first}";
                });
                session.Move(end);
                await Wait(() => observed.Dragged >= 1);
                session.Up(end);
                await Wait(() => observed.Up >= 1 && GetAsyncKeyState(1) >= 0);
                session.Drag(start, end);
                await Wait(() => observed.Up >= 2 && observed.Dragged >= 2,
                    diagnostic: () => $"down={observed.Down}, up={observed.Up}, dragged={observed.Dragged}, held={GetAsyncKeyState(1) < 0}, closed={session.IsClosed}");
                session.Scroll(end, 0, -1);
                await Wait(() => observed.Scroll >= 1);
            }
            using (var cancel = new CancellationTokenSource())
            using (var session = pointer.OpenSession(display, TimeSpan.FromSeconds(5), cancel.Token))
            {
                session.Down(start); await Wait(() => observed.Down >= 3);
                cancel.Cancel(); await session.Completion.WaitAsync(TimeSpan.FromSeconds(5));
                await Wait(() => observed.Up >= 3 && GetAsyncKeyState(1) >= 0);
                try { session.Move(end); throw new Exception("Cancelled session admitted input."); }
                catch (ObjectDisposedException) { }
            }
            using (var session = pointer.OpenSession(display, TimeSpan.FromMilliseconds(500)))
            {
                session.Down(start); await Wait(() => observed.Down >= 4);
                await session.Completion.WaitAsync(TimeSpan.FromSeconds(5));
                await Wait(() => observed.Up >= 4 && GetAsyncKeyState(1) >= 0);
            }
            var closing = pointer.OpenSession(display, TimeSpan.FromSeconds(5));
            closing.Down(start); await Wait(() => observed.Down >= 5);
            closing.Dispose();
            await Wait(() => observed.Up >= 5 && GetAsyncKeyState(1) >= 0);
            if (observed.Control != 0) throw new Exception("Control window received pointer input.");
            Console.WriteLine($"PASS native display pointer drag, scroll, stale denial, cancellation, expiry, close and held release; control input=0; displays={displays.Count}; control display={(controlDisplay is null ? "unavailable" : "separate")}");
        }
        finally { SetCursorPos(original.X, original.Y); if (foreground != 0) SetForegroundWindow(foreground); }
    }

    private static async Task Wait(Func<bool> ready, [System.Runtime.CompilerServices.CallerLineNumber] int line = 0, Func<string>? diagnostic = null)
    {
        for (int attempt = 0; attempt < 500; attempt++) { if (ready()) return; await Task.Delay(10); }
        throw new Exception($"Native display pointer event did not reach the fixture (line {line}): {diagnostic?.Invoke()}");
    }
    private static async Task DeniedDesktop(PointerDisplay display)
    {
        // Use a private, non-input desktop without switching the user's desktop.
        var finished = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        new Thread(() =>
        {
            nint original = GetThreadDesktop(GetCurrentThreadId());
            nint isolated = 0;
            try
            {
                isolated = CreateDesktopW("ExtPointerFixture-" + Guid.NewGuid(), 0, 0, 0, 0x01ff, 0);
                if (isolated == 0 || !SetThreadDesktop(isolated)) throw new Exception("Could not create the non-input permission fixture.");
                try { using var session = new DisplayPointer().OpenSession(display, TimeSpan.FromSeconds(1)); throw new Exception("A non-input desktop admitted pointer input."); }
                catch (SurfaceException error) when (error.Code == SurfaceError.Permission) { }
                finished.TrySetResult();
            }
            catch (Exception error) { finished.TrySetException(error); }
            finally { SetThreadDesktop(original); if (isolated != 0) CloseDesktop(isolated); }
        }) { IsBackground = true }.Start();
        await finished.Task.WaitAsync(TimeSpan.FromSeconds(5));
    }
    private sealed class MouseObserver : IDisposable
    {
        readonly NativeFixture.FixtureWindows fixture;
        readonly nint first, second;
        nint oldFirst, oldSecond;
        readonly WindowProc callback;
        int down, up, dragged, scroll, control;
        internal int Down => Volatile.Read(ref down);
        internal int Up => Volatile.Read(ref up);
        internal int Dragged => Volatile.Read(ref dragged);
        internal int Scroll => Volatile.Read(ref scroll);
        internal int Control => Volatile.Read(ref control);
        internal MouseObserver(NativeFixture.FixtureWindows fixture, nint first, nint second)
        {
            this.fixture = fixture; this.first = first; this.second = second; callback = Observe;
            var address = Marshal.GetFunctionPointerForDelegate(callback);
            fixture.Invoke(() => { oldFirst = SetWindowLongPtrW(first, -4, address); oldSecond = SetWindowLongPtrW(second, -4, address); return true; });
            if (oldFirst == 0 || oldSecond == 0) throw new Exception("Could not observe fixture pointer messages.");
        }
        nint Observe(nint window, uint message, nuint wParam, nint lParam)
        {
            bool input = message is 0x0201 or 0x0202 or 0x0203 or 0x020a or 0x020e || message == 0x0200 && (wParam & 1) != 0;
            if (window == first)
            {
                // A rapid second press can be a double-click message. It
                // still represents an actual native button-down transition.
                if (message is 0x0201 or 0x0203) Interlocked.Increment(ref down);
                if (message == 0x0202) Interlocked.Increment(ref up);
                if (message == 0x0200 && (wParam & 1) != 0) Interlocked.Increment(ref dragged);
                if (message is 0x020a or 0x020e) Interlocked.Increment(ref scroll);
            }
            else if (input) Interlocked.Increment(ref control);
            return CallWindowProcW(window == first ? oldFirst : oldSecond, window, message, wParam, lParam);
        }
        public void Dispose() => fixture.Invoke(() => { SetWindowLongPtrW(first, -4, oldFirst); SetWindowLongPtrW(second, -4, oldSecond); return true; });
    }
    [UnmanagedFunctionPointer(CallingConvention.Winapi)]
    private delegate nint WindowProc(nint window, uint message, nuint wParam, nint lParam);
    [DllImport("user32.dll", ExactSpelling = true)] static extern nint SetWindowLongPtrW(nint window, int index, nint value);
    [DllImport("user32.dll", ExactSpelling = true)] static extern nint CallWindowProcW(nint proc, nint window, uint message, nuint wParam, nint lParam);
    [DllImport("user32.dll")] static extern bool MoveWindow(nint window, int x, int y, int width, int height, bool repaint);
    [DllImport("user32.dll")] static extern bool GetCursorPos(out SurfacePoint point);
    [DllImport("user32.dll")] static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] static extern short GetAsyncKeyState(int key);
    [DllImport("user32.dll")] static extern nint GetForegroundWindow();
    [DllImport("user32.dll")] static extern nint WindowFromPoint(SurfacePoint point);
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(nint window);
    [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
    [DllImport("user32.dll")] static extern nint GetThreadDesktop(uint thread);
    [DllImport("user32.dll")] static extern bool SetThreadDesktop(nint desktop);
    [DllImport("user32.dll")] static extern bool CloseDesktop(nint desktop);
    [DllImport("user32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)] static extern nint CreateDesktopW(string name, nint device, nint mode, uint flags, uint access, nint security);
}
