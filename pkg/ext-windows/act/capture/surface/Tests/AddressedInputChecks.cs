using Ext.System.Windows;

/// <summary>Input for a desktop that a person is using: which messages go to which window, and when they stop.</summary>
internal static class AddressedInputChecks
{
    private static readonly TimeSpan Wait = TimeSpan.FromSeconds(2);

    internal static void Run()
    {
        var native = new FakeWindow { Under = 420, Keyboard = 421 };
        var surface = new WindowSurface(native);
        var target = surface.ObserveWindow(42);

        surface.ClickWindow(target, new(3, 4), PointerButton.Right, Wait);
        Sent(native, "a click goes to the control under the point", (420, 0x0204, 2, At(3, 4)), (420, 0x0205, 0, At(3, 4)));
        surface.MoveInWindow(target, new(1, 2), Wait);
        Sent(native, "a move holds no button", (420, 0x0200, 0, At(1, 2)));
        surface.DragInWindow(target, new(1, 1), new(9, 5), Wait);
        Sent(native, "a drag stays with the control it began in", (420, 0x0200, 0, At(1, 1)), (420, 0x0201, 1, At(1, 1)),
            (420, 0x0200, 1, At(5, 3)), (420, 0x0200, 1, At(9, 5)), (420, 0x0202, 0, At(9, 5)));
        surface.ScrollWindow(target, new(3, 4), 1, -274, Wait);
        nint screen = At(-17, 8); // the window is at -20, 4
        Sent(native, "a scroll is split into what a message holds", (420, 0x020a, Wheel(-273), screen),
            (420, 0x020a, Wheel(-1), screen), (420, 0x020e, Wheel(1), screen));

        surface.TypeInWindow(target, "a\r\n\n🧪", 4, Wait);
        Sent(native, "text goes to the control with the keyboard", (421, 0x0102, 'a', 1), (421, 0x0102, '\r', 1),
            (421, 0x0102, '\r', 1), (421, 0x0102, 0xd83e, 1), (421, 0x0102, 0xddea, 1));
        surface.PressKeyInWindow(target, "enter", false, Wait);
        Sent(native, "a key has its scan code", (421, 0x0100, 0x0d, 0x1c0001), (421, 0x0101, 0x0d, Up(0x1c0001)));
        surface.PressKeyInWindow(target, "left", false, Wait);
        Sent(native, "an arrow isn't the number pad's", (421, 0x0100, 0x25, 0x11c0001), (421, 0x0101, 0x25, Up(0x11c0001)));

        // Refused before anything is sent.
        Throws<ArgumentException>(() => surface.TypeInWindow(target, "a\u0016", 9, Wait));
        Throws<ArgumentException>(() => surface.TypeInWindow(target, "\ud800", 9, Wait));
        Throws<ArgumentException>(() => surface.PressKeyInWindow(target, "no such key", false, Wait));
        Throws<ArgumentOutOfRangeException>(() => surface.DragInWindow(target, new(1, 1), new(10, 1), Wait));
        Fails(SurfaceError.LimitExceeded, () => surface.TypeInWindow(target, "abc", 2, Wait));
        Fails(SurfaceError.Unsupported, () => surface.PressKeyInWindow(target, "enter", true, Wait));
        Fails(SurfaceError.Unsupported, () => surface.PressKeyInWindow(target, "a", true, Wait));
        native.Hung = true;
        Fails(SurfaceError.Timeout, () => surface.ClickWindow(target, new(3, 4), PointerButton.Left, Wait));
        Fails(SurfaceError.Timeout, () => surface.TypeInWindow(target, "a", 9, Wait));
        native.Hung = false;
        native.Hit = false;
        Fails(SurfaceError.NotFocused, () => surface.MoveInWindow(target, new(1, 1), Wait));
        native.Hit = true;
        native.Keyboard = 0;
        Fails(SurfaceError.NotFocused, () => surface.TypeInWindow(target, "a", 9, Wait));
        native.Keyboard = 421;
        native.Focus = 43;
        Fails(SurfaceError.NotFocused, () => surface.ScrollWindow(target, new(1, 1), 0, 1, Wait));
        Fails(SurfaceError.NotFocused, () => surface.PressKeyInWindow(target, "enter", false, Wait));
        native.Focus = 42;
        Sent(native, "refused input sent nothing");

        // The person moves on while text is typed.
        native.AfterPost = _ => native.Keyboard = 422;
        Fails(SurfaceError.NotFocused, () => surface.TypeInWindow(target, "🧪b", 9, Wait));
        Sent(native, "typing stops between characters", (421, 0x0102, 0xd83e, 1), (421, 0x0102, 0xddea, 1));
        native.Keyboard = 421;
        native.AfterPost = _ => native.Focus = 43;
        surface.PressKeyInWindow(target, "enter", false, Wait);
        Sent(native, "a pressed key is released where it was pressed", (421, 0x0100, 0x0d, 0x1c0001), (421, 0x0101, 0x0d, Up(0x1c0001)));
        native.Focus = 42;

        // A full queue is waited for, and a button that is down comes up again.
        native.AfterPost = null;
        native.FullQueue = 3;
        surface.MoveInWindow(target, new(1, 2), Wait);
        Sent(native, "a full queue is tried again", (420, 0x0200, 0, At(1, 2)));
        native.FullQueue = int.MaxValue;
        Cancels(() => surface.MoveInWindow(target, new(1, 2), TimeSpan.FromMilliseconds(50)));
        native.FullQueue = 0;
        native.AfterPost = message => { if (message == 0x0201) native.FullQueue = 20; };
        Cancels(() => surface.DragInWindow(target, new(1, 1), new(9, 5), TimeSpan.FromMilliseconds(40)));
        Sent(native, "a drag that ran out of time lets go", (420, 0x0200, 0, At(1, 1)), (420, 0x0201, 1, At(1, 1)), (420, 0x0202, 0, At(9, 5)));
        native.AfterPost = null;

        native.Focus = 43;
        surface.ActivateWindow(target, Wait);
        Check(native.Focus == 42, "the window came to the front");
        native.Focus = 43;
        native.RefuseActivation = true;
        Fails(SurfaceError.Permission, () => surface.ActivateWindow(target, TimeSpan.FromMilliseconds(30)));
        Check(native.Events.Count == 0 && native.Cursor == default, "nothing went through the shared input");
        Console.WriteLine("PASS input addressed to one window and its controls, and activation");
    }

    private static nint At(int x, int y) => (nint)(uint)((ushort)y << 16 | (ushort)x);
    private static nuint Wheel(int steps) => (uint)(steps * 120 << 16);
    private static nint Up(nint stroke) => stroke | unchecked((nint)0xc0000000L);

    private static void Sent(FakeWindow native, string what, params (nint, uint, nuint, nint)[] expected)
    {
        Check(native.Posted.SequenceEqual(expected), $"{what}: {string.Join(" ", native.Posted)}");
        native.Posted.Clear();
    }

    private static void Fails(SurfaceError code, Action work)
    {
        try { work(); }
        catch (SurfaceException e) when (e.Code == code) { return; }
        throw new Exception($"Expected {code}");
    }

    private static void Throws<T>(Action work) where T : Exception
    {
        try { work(); }
        catch (T) { return; }
        throw new Exception($"Expected {typeof(T).Name}");
    }

    private static void Cancels(Action work)
    {
        try { work(); }
        catch (SurfaceException e) when (e.Code == SurfaceError.Timeout) { return; }
        catch (OperationCanceledException) { return; }
        catch (TimeoutException) { return; }
        throw new Exception("Expected the deadline to end the input");
    }

    private static void Check(bool ok, string description)
    {
        if (!ok) throw new Exception(description);
    }
}
