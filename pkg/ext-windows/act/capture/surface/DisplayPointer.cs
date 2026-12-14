namespace Webong.Ext.System.Windows;

/// <summary>An explicit display snapshot, in physical desktop pixels.</summary>
public sealed record PointerDisplay(string Id, int X, int Y, int Width, int Height,
    string CoordinateSpace = "display-top-left-physical-pixels");

/// <summary>Display-scoped input. These grants are separate from window input.</summary>
public sealed class DisplayPointer
{
    private readonly IDisplayPointerNative native;
    public DisplayPointer() : this(new Win32Surface())
    {
        if (!OperatingSystem.IsWindowsVersionAtLeast(10, 0, 15063))
            throw new PlatformNotSupportedException("Windows 10 version 1703 or later is required.");
    }
    internal DisplayPointer(IDisplayPointerNative native) => this.native = native;
    public IReadOnlyList<PointerDisplay> Displays() => Array.AsReadOnly(native.Displays());

    public DisplayPointerSession OpenSession(PointerDisplay display, TimeSpan maxDuration,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(display);
        if (maxDuration <= TimeSpan.Zero || maxDuration > TimeSpan.FromHours(1) || display.Width <= 0 || display.Height <= 0
            || string.IsNullOrEmpty(display.Id) || display.CoordinateSpace != "display-top-left-physical-pixels")
            throw new ArgumentOutOfRangeException(nameof(maxDuration));
        lock (WindowSurface.InputGate)
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (WindowSurface.ActiveSession is not null) throw WindowSurface.Failure(SurfaceError.InputBusy, "Ext input has another owner.");
            Revalidate(display, cancellationToken);
            foreach (ushort key in new ushort[] { 1, 2, 4, 5, 6 })
                if (native.IsDown(key)) throw WindowSurface.Failure(SurfaceError.InputBusy, "Another input owner holds a button.");
            var session = new DisplayPointerSession(this, native, display);
            WindowSurface.ActiveSession = session;
            session.Arm(maxDuration, cancellationToken);
            return session;
        }
    }

    internal void Revalidate(PointerDisplay display, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (!native.InputAllowed()) throw WindowSurface.Failure(SurfaceError.Permission, "The input desktop is unavailable.");
        if (!native.Displays().Contains(display)) throw WindowSurface.Failure(SurfaceError.Stale, "The selected display changed.");
    }
}

/// <summary>One held-button owner, ended by disposal, cancellation, lease expiry or native failure.</summary>
public sealed class DisplayPointerSession : IDisposable
{
    private readonly DisplayPointer pointer;
    private readonly IDisplayPointerNative native;
    public PointerDisplay Display { get; }
    private readonly List<PointerButton> held = [];
    private readonly TaskCompletionSource completion = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private Timer? expiry, monitor;
    private CancellationTokenRegistration cancellation;
    private bool closed;
    private Exception? releaseFailure;
    internal DisplayPointerSession(DisplayPointer pointer, IDisplayPointerNative native, PointerDisplay display) =>
        (this.pointer, this.native, Display) = (pointer, native, display);
    public Task Completion => completion.Task;
    public bool IsClosed { get { lock (WindowSurface.InputGate) return closed; } }
    public Exception? CleanupError { get { lock (WindowSurface.InputGate) return releaseFailure; } }

    internal void Arm(TimeSpan duration, CancellationToken token)
    {
        expiry = new Timer(_ => End(), null, duration, Timeout.InfiniteTimeSpan);
        monitor = new Timer(_ => CheckDisplay(), null, TimeSpan.FromMilliseconds(100), TimeSpan.FromMilliseconds(100));
        cancellation = token.UnsafeRegister(_ => End(), null);
        if (closed) cancellation.Unregister();
    }

    public void Move(SurfacePoint point, CancellationToken cancellationToken = default) => Run(cancellationToken, () => Position(point, cancellationToken));
    public void Down(SurfacePoint point, PointerButton button = PointerButton.Left, CancellationToken cancellationToken = default) =>
        Run(cancellationToken, () =>
        {
            if (held.Contains(button)) throw new InvalidOperationException("The button is already held.");
            var (key, down, _) = WindowSurface.Button(button);
            Position(point, cancellationToken);
            if (native.IsDown(key)) throw WindowSurface.Failure(SurfaceError.InputBusy, "The button has another owner.");
            Send(down); held.Add(button);
        });
    public void Up(SurfacePoint point, PointerButton button = PointerButton.Left, CancellationToken cancellationToken = default) =>
        Run(cancellationToken, () =>
        {
            if (!held.Contains(button)) throw new InvalidOperationException("The button is not held.");
            Position(point, cancellationToken);
            Send(WindowSurface.Button(button).Up); held.Remove(button);
        });
    public void Drag(SurfacePoint start, SurfacePoint end, PointerButton button = PointerButton.Left,
        CancellationToken cancellationToken = default) => Run(cancellationToken, () =>
        {
            CheckPoint(start); CheckPoint(end);
            Down(start, button, cancellationToken);
            Move(end, cancellationToken);
            Up(end, button, cancellationToken);
        });
    public void Scroll(SurfacePoint point, int deltaX, int deltaY, CancellationToken cancellationToken = default) =>
        Run(cancellationToken, () =>
        {
            if (deltaX is < -1_000_000 or > 1_000_000 || deltaY is < -1_000_000 or > 1_000_000)
                throw new ArgumentOutOfRangeException(nameof(deltaX));
            Position(point, cancellationToken);
            if (deltaY != 0) Send(NativeInput.Mouse(0x0800, checked(deltaY * 120)));
            if (deltaX != 0) { pointer.Revalidate(Display, cancellationToken); Send(NativeInput.Mouse(0x1000, checked(deltaX * 120))); }
        });

    private void CheckPoint(SurfacePoint point)
    {
        if (point.X < 0 || point.Y < 0 || point.X >= Display.Width || point.Y >= Display.Height)
            throw new ArgumentOutOfRangeException(nameof(point), "The point is outside the approved display.");
    }
    private void Position(SurfacePoint point, CancellationToken token)
    {
        pointer.Revalidate(Display, token);
        CheckPoint(point);
        foreach (ushort key in new ushort[] { 1, 2, 4, 5, 6 })
            if (!held.Any(button => WindowSurface.Button(button).Key == key) && native.IsDown(key))
                throw WindowSurface.Failure(SurfaceError.InputBusy, "Another input owner holds a button.");
        var screen = new SurfacePoint(checked(Display.X + point.X), checked(Display.Y + point.Y));
        native.MoveCursor(screen);
        pointer.Revalidate(Display, token);
        if (!native.CursorAt(screen)) throw WindowSurface.Failure(SurfaceError.Permission, "Windows did not admit the pointer position.");
    }
    private void Send(NativeInput input)
    {
        if (native.Send([input]) != 1) throw WindowSurface.Failure(SurfaceError.Permission, "Windows did not admit pointer input.");
    }
    private void Run(CancellationToken token, Action action)
    {
        lock (WindowSurface.InputGate)
        {
            ObjectDisposedException.ThrowIf(closed, this);
            try { token.ThrowIfCancellationRequested(); action(); }
            catch { End(); throw; }
        }
    }
    private void CheckDisplay()
    {
        lock (WindowSurface.InputGate)
        {
            if (closed) return;
            try { pointer.Revalidate(Display, default); }
            catch { End(); }
        }
    }
    private void End()
    {
        lock (WindowSurface.InputGate)
        {
            if (closed) return;
            closed = true; expiry?.Dispose(); monitor?.Dispose(); cancellation.Unregister();
            // Send global button-up events without moving the cursor or
            // requiring the old display to remain attached.
            foreach (var button in Enumerable.Reverse(held))
            {
                bool released = false;
                Exception? attemptFailure = null;
                for (int i = 0; i < 3 && !released; i++)
                {
                    try { released = native.Send([WindowSurface.Button(button).Up]) == 1; }
                    catch (Exception error) { attemptFailure = error; }
                }
                if (!released) releaseFailure ??= attemptFailure ?? WindowSurface.Failure(SurfaceError.Permission, "Windows refused release of held input.");
            }
            held.Clear();
            if (ReferenceEquals(WindowSurface.ActiveSession, this)) WindowSurface.ActiveSession = null;
            if (releaseFailure is not null) completion.TrySetException(releaseFailure); else completion.TrySetResult();
        }
    }
    public void Dispose() { End(); if (releaseFailure is not null) throw releaseFailure; }
}

internal interface IDisplayPointerNative
{
    PointerDisplay[] Displays();
    bool InputAllowed();
    void MoveCursor(SurfacePoint point);
    bool CursorAt(SurfacePoint point);
    bool IsDown(ushort key);
    int Send(NativeInput[] events);
}
