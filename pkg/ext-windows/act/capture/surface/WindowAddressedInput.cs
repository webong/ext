using System.Buffers;
using System.Diagnostics;
using System.Text;

namespace EXT.IO.Kit.Surface;

/// <summary>
/// Input for a window on a desktop that a person is using. SendInput goes to whichever window has the focus
/// when Windows dispatches it, so these methods post messages to the selected window, or to the control of it
/// that is under the point or has the keyboard. A focus change can't send them anywhere else.
/// </summary>
/// <remarks>
/// Messages are queued in order and the window handles them in its own time. They don't move the cursor or
/// change the state of the keys and buttons, so a program that reads those doesn't see this input.
/// </remarks>
public sealed partial class WindowSurface
{
    private const nuint LeftHeld = 1, RightHeld = 2, MiddleHeld = 0x10;
    private const int WheelStepsPerMessage = 273; // the delta is a signed 16-bit count of 1/120 steps

    internal bool CanCapture(WindowReference target) => native.CaptureAllowed(Revalidate(target).Handle);

    internal bool IsForeground(WindowReference target) => native.Foreground() == Revalidate(target).Handle;

    /// <summary>Asks Windows to put the window in front. Windows decides, and often refuses a background program.</summary>
    internal void ActivateWindow(WindowReference target, TimeSpan timeout)
    {
        var started = Stopwatch.StartNew();
        lock (InputGate)
        {
            var selected = Revalidate(target);
            if (native.Foreground() == selected.Handle) return;
            native.Activate(selected.Handle);
            while (native.Foreground() != selected.Handle)
            {
                if (started.Elapsed >= timeout)
                    throw Failure(SurfaceError.Permission, "Windows kept another window in front.");
                Thread.Sleep(10);
            }
        }
    }

    internal void ClickWindow(WindowReference target, SurfacePoint point, PointerButton button, TimeSpan timeout) =>
        PostInput(target, timeout, (selected, token) =>
        {
            var (window, client) = Aim(target, selected, point, token);
            var (press, held) = button switch
            {
                PointerButton.Left => (0x0201u, LeftHeld),
                PointerButton.Right => (0x0204u, RightHeld),
                PointerButton.Middle => (0x0207u, MiddleHeld),
                _ => throw new ArgumentOutOfRangeException(nameof(button))
            };
            Post(window, press, held, client, token);
            PostRelease(window, press + 1, client);
        });

    internal void MoveInWindow(WindowReference target, SurfacePoint point, TimeSpan timeout) =>
        PostInput(target, timeout, (selected, token) =>
        {
            var (window, client) = Aim(target, selected, point, token);
            Post(window, 0x0200, 0, client, token);
        });

    /// <summary>Drags with the left button. The control under <paramref name="start"/> gets the whole gesture, as a captured mouse would.</summary>
    internal void DragInWindow(WindowReference target, SurfacePoint start, SurfacePoint end, TimeSpan timeout) =>
        PostInput(target, timeout, (selected, token) =>
        {
            var finish = ScreenPoint(selected.Bounds, end);
            var (window, from) = Aim(target, selected, start, token);
            var to = Coordinates(native.ToClient(window, finish));
            var middle = Coordinates(native.ToClient(window, ScreenPoint(selected.Bounds,
                new(start.X + (end.X - start.X) / 2, start.Y + (end.Y - start.Y) / 2))));
            Post(window, 0x0200, 0, from, token);
            Post(window, 0x0201, LeftHeld, from, token);
            try
            {
                Post(window, 0x0200, LeftHeld, middle, token);
                Post(window, 0x0200, LeftHeld, to, token);
            }
            finally { PostRelease(window, 0x0202, to); }
        });

    /// <summary>Turns the wheel by steps: positive is away from the user, and right.</summary>
    internal void ScrollWindow(WindowReference target, SurfacePoint point, int deltaX, int deltaY, TimeSpan timeout) =>
        PostInput(target, timeout, (selected, token) =>
        {
            var (window, _) = Aim(target, selected, point, token);
            var screen = Coordinates(ScreenPoint(selected.Bounds, point)); // the wheel's point is on the screen
            foreach (var (message, delta) in new[] { (0x020au, deltaY), (0x020eu, deltaX) })
                for (int left = delta; left != 0;)
                {
                    int steps = Math.Clamp(left, -WheelStepsPerMessage, WheelStepsPerMessage);
                    Post(window, message, (nuint)(uint)(steps * 120 << 16), screen, token);
                    left -= steps;
                }
        });

    /// <summary>Types text as characters. A line break is the Enter key's character.</summary>
    internal void TypeInWindow(WindowReference target, string text, int maxRunes, TimeSpan timeout)
    {
        ArgumentException.ThrowIfNullOrEmpty(text);
        text = text.Replace("\r\n", "\r").Replace('\n', '\r');
        int count = 0;
        for (int offset = 0; offset < text.Length;)
        {
            if (Rune.DecodeFromUtf16(text.AsSpan(offset), out var rune, out var consumed) != OperationStatus.Done)
                throw new ArgumentException("The text contains invalid UTF-16.", nameof(text));
            // Controls read other control characters as shortcuts, such as 0x16 to paste.
            if (Rune.IsControl(rune) && rune.Value is not ('\t' or '\r'))
                throw new ArgumentException("The text contains a control character.", nameof(text));
            if (++count > maxRunes) throw Failure(SurfaceError.LimitExceeded, "The text exceeds the input rune limit.");
            offset += consumed;
        }
        PostInput(target, timeout, (selected, token) =>
        {
            var window = KeyboardWindow(target, selected, token);
            for (int offset = 0; offset < text.Length; offset++)
            {
                // Stop when the person moves to another window or control, but not inside a surrogate pair.
                if (!char.IsLowSurrogate(text[offset]) && KeyboardWindow(target, selected, token) != window)
                    throw FocusFailure();
                Post(window, 0x0102, text[offset], 1, token);
            }
        });
    }

    internal void PressKeyInWindow(WindowReference target, string key, bool modified, TimeSpan timeout)
    {
        // Programs read Shift, Ctrl and Alt from the keyboard's own state, which a message doesn't change.
        if (modified) throw Failure(SurfaceError.Unsupported, "A key with modifiers can't be addressed to one window.");
        if (!Keys.TryGetValue(key.Trim(), out var code)) throw new ArgumentException("Unsupported keyboard key.", nameof(key));
        PostInput(target, timeout, (selected, token) =>
        {
            foreach (var held in Modifiers.Values) RequireReleased(held);
            RequireReleased(0x5c); // right Windows key
            var window = KeyboardWindow(target, selected, token);
            // Repeat count, scan code, and the bit that tells the arrows and Delete from the number pad.
            nint stroke = 1 | (nint)native.ScanCode(code) << 16 | (code is >= 0x25 and <= 0x28 or 0x2e ? 1 << 24 : 0);
            Post(window, 0x0100, code, stroke, token);
            PostRelease(window, 0x0101, stroke | unchecked((nint)0xc0000000), code);
        });
    }

    private void PostInput(WindowReference target, TimeSpan timeout, Action<NativeWindow, CancellationToken> action) =>
        RunInput(target, timeout, default, token => action(CheckFocus(target, token), token));

    /// <summary>The window of the target under a point, and the point in its client area.</summary>
    private (nint Window, nint Client) Aim(WindowReference target, NativeWindow selected, SurfacePoint point, CancellationToken token)
    {
        var screen = ScreenPoint(selected.Bounds, point);
        var window = native.HitWindow(selected, screen);
        var client = Coordinates(native.ToClient(window, screen));
        Ready(target, window, token);
        return (window, client);
    }

    private nint KeyboardWindow(WindowReference target, NativeWindow selected, CancellationToken token)
    {
        var window = native.KeyboardWindow(selected);
        if (window == 0) throw FocusFailure();
        Ready(target, window, token);
        return window;
    }

    private void Ready(WindowReference target, nint window, CancellationToken token)
    {
        if (!native.Responds(window)) throw Failure(SurfaceError.Timeout, "The selected window isn't responding.");
        CheckFocus(target, token);
    }

    private static nint Coordinates(SurfacePoint point) =>
        point.X is < short.MinValue or > short.MaxValue || point.Y is < short.MinValue or > short.MaxValue
            ? throw Failure(SurfaceError.Unsupported, "The point is outside what a window message can carry.")
            : (nint)(uint)((ushort)point.Y << 16 | (ushort)point.X);

    private void Post(nint window, uint message, nuint wParam, nint lParam, CancellationToken token)
    {
        while (!native.Post(window, message, wParam, lParam))
        {
            token.ThrowIfCancellationRequested(); // the window's queue is full
            Thread.Sleep(5);
        }
    }

    // A press that is queued gets its release, whatever happened to the deadline.
    private void PostRelease(nint window, uint message, nint lParam, nuint wParam = 0)
    {
        for (int attempt = 0; attempt < 100; attempt++)
        {
            if (native.Post(window, message, wParam, lParam)) return;
            Thread.Sleep(5);
        }
        throw Failure(SurfaceError.Unavailable, "The window's queue has no room for the release.");
    }
}
