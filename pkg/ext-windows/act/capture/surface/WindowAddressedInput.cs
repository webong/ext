using System.Diagnostics;

namespace Webong.Ext.System.Windows;

public sealed partial class WindowSurface
{
    internal bool CanCapture(WindowReference target) => native.CaptureAllowed(Revalidate(target).Handle);

    internal bool IsForeground(WindowReference target) => native.Foreground() == Revalidate(target).Handle;

    // The Ext session uses window messages because SendInput routes through whichever
    // window owns desktop focus when Windows dispatches it.
    internal void ClickWindow(WindowReference target, SurfacePoint point, PointerButton button, TimeSpan timeout)
    {
        lock (InputGate)
        {
            var started = Stopwatch.StartNew();
            var selected = CheckFocus(target, default);
            var client = native.WindowClientPoint(selected.Handle, ScreenPoint(selected.Bounds, point));
            CheckFocus(target, default);
            var remaining = timeout - started.Elapsed;
            if (remaining < TimeSpan.FromMilliseconds(2))
                throw Failure(SurfaceError.Timeout, "The window click deadline expired.");
            var pressMS = (uint)(remaining.TotalMilliseconds / 2);
            SurfaceException? pressFailure = null;
            try
            {
                native.SendWindowButton(selected.Handle, client, button, true, pressMS);
            }
            catch (SurfaceException error)
            {
                pressFailure = error;
                if (error.Code is SurfaceError.Permission or SurfaceError.Stale) throw;
            }

            // A hung recipient may already have seen the down message. Offer its paired up
            // to the original window, even if focus or bounds changed during the press.
            try
            {
                if (!native.MatchesIdentity(selected))
                    throw Failure(SurfaceError.Stale, "The selected window changed during the click.");
                var releaseMS = (uint)Math.Clamp((timeout - started.Elapsed).TotalMilliseconds, 1, int.MaxValue);
                native.SendWindowButton(selected.Handle, client, button, false, releaseMS);
            }
            catch (SurfaceException) when (pressFailure is not null)
            {
                throw pressFailure;
            }

            if (pressFailure is not null) throw pressFailure;
        }
    }
}
