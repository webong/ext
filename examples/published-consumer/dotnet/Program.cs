// Uses EXT.IO.Windows.Surface the way an app would, from the published package only: observe the
// visible top-level windows, capture one, and check that input to a window that has gone away is
// refused. The interactive pointer fixture (foreground windows, real SendInput) is the package's
// own test, EXT.IO.Windows.Surface.Tests --require-interactive.
using EXT.IO.Kit.Surface;

var surface = new WindowSurface();
var snapshot = surface.ObserveWindows(maxWindows: 64);
Console.WriteLine($"observed {snapshot.Windows.Count} windows (truncated: {snapshot.Truncated})");

foreach (var window in snapshot.Windows)
{
    try
    {
        var capture = await surface.CaptureAsync(window, new CaptureOptions(MaxPixels: 4_000_000, MaxBytes: 16 << 20, Timeout: TimeSpan.FromSeconds(5)));
        if (capture.Format != "image/png" || capture.Width <= 0 || capture.Height <= 0) throw new Exception("bad capture");
        Console.WriteLine($"captured {capture.Width}x{capture.Height} {capture.Format} from {window.Id}");
        break;
    }
    catch (SurfaceException e) when (e.Code is SurfaceError.Unavailable or SurfaceError.Permission or SurfaceError.Stale or SurfaceError.LimitExceeded)
    {
        Console.WriteLine($"skip {window.Id}: {e.Code}");
    }
}

// A handle no window has: observation must fail with a typed error, not act on something else.
try
{
    var gone = surface.ObserveWindow(unchecked((nint)0x7ffffff0));
    surface.Click(gone, new SurfacePoint(1, 1), PointerButton.Left);
    throw new Exception("input to a missing window was not refused");
}
catch (SurfaceException e)
{
    Console.WriteLine($"PASS missing window refused: {e.Code}");
}
