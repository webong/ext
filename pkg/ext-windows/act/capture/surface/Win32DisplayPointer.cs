using System.Runtime.ExceptionServices;
using System.Runtime.InteropServices;
using System.Text;

namespace Webong.Ext.System.Windows;

internal sealed partial class Win32Surface
{
    void IDisplayPointerNative.MoveCursor(SurfacePoint screen)
    {
        using var coordinates = new PhysicalCoordinates();
        int left = GetSystemMetrics(76), top = GetSystemMetrics(77);
        int width = GetSystemMetrics(78), height = GetSystemMetrics(79);
        long x = (long)screen.X - left, y = (long)screen.Y - top;
        if (width <= 0 || height <= 0 || x < 0 || y < 0 || x >= width || y >= height)
            throw WindowSurface.Failure(SurfaceError.Stale, "The display layout changed.");
        // Position at the pixel centre in the normalized virtual desktop.
        // Actual motion must use the same ordered SendInput stream as button
        // transitions; SetCursorPos can overtake queued button-down events.
        int normalizedX = (int)Math.Min(65535, (x * 65536 + 32768) / width);
        int normalizedY = (int)Math.Min(65535, (y * 65536 + 32768) / height);
        const uint moveAbsoluteVirtualNoCoalesce = 0x0001 | 0x2000 | 0x4000 | 0x8000;
        if (Send([NativeInput.MousePosition(normalizedX, normalizedY, moveAbsoluteVirtualNoCoalesce)]) != 1)
            throw WindowSurface.Failure(SurfaceError.Permission, "Windows did not admit pointer motion.");
        if (!SpinWait.SpinUntil(() => CursorAt(screen), TimeSpan.FromMilliseconds(100)))
            throw WindowSurface.Failure(SurfaceError.Permission, "Windows did not admit the pointer position.");
    }

    public PointerDisplay[] Displays()
    {
        using var coordinates = new PhysicalCoordinates();
        var result = new List<PointerDisplay>();
        ExceptionDispatchInfo? failure = null;
        if (!EnumDisplayMonitors(0, 0, (nint monitor, nint dc, ref Rect bounds, nint data) =>
        {
            try
            {
                var info = new MonitorInfo { Size = Marshal.SizeOf<MonitorInfo>(), Device = "" };
                if (!GetMonitorInfoW(monitor, ref info)) throw Win32Failure("GetMonitorInfo");
                var device = new DisplayDevice { Size = Marshal.SizeOf<DisplayDevice>(), Name = "", Description = "", ID = "", Key = "" };
                if (!EnumDisplayDevicesW(info.Device, 0, ref device, 1) || string.IsNullOrEmpty(device.ID))
                    throw Win32Failure("EnumDisplayDevices");
                var rect = info.Bounds;
                if (rect.Right <= rect.Left || rect.Bottom <= rect.Top || result.Count >= 64)
                    throw WindowSurface.Failure(SurfaceError.LimitExceeded, "Display bounds or count are invalid.");
                result.Add(new PointerDisplay(device.ID, rect.Left, rect.Top, checked(rect.Right - rect.Left), checked(rect.Bottom - rect.Top)));
                return true;
            }
            catch (Exception error) { failure = ExceptionDispatchInfo.Capture(error); return false; }
        }, 0))
        {
            failure?.Throw();
            throw Win32Failure("EnumDisplayMonitors");
        }
        failure?.Throw();
        if (result.Count == 0) throw WindowSurface.Failure(SurfaceError.Unavailable, "No active displays are available.");
        return result.ToArray();
    }

    public bool InputAllowed()
    {
        var input = OpenInputDesktop(0, false, 0x0001 | 0x0080); // read/write desktop objects
        if (input == 0) return false;
        try {
            var name = DesktopName(input);
            return name.Length != 0 && name == DesktopName(GetThreadDesktop(GetCurrentThreadId()));
        }
        finally { CloseDesktop(input); }
    }
    private static string DesktopName(nint desktop)
    {
        var name = new StringBuilder(256);
        return desktop != 0 && GetUserObjectInformationW(desktop, 2, name, name.Capacity * 2, out _) ? name.ToString() : "";
    }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct MonitorInfo
    {
        internal int Size;
        internal Rect Bounds, Work;
        internal uint Flags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] internal string Device;
    }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct DisplayDevice
    {
        internal int Size;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] internal string Name;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] internal string Description;
        internal uint Flags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] internal string ID;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] internal string Key;
    }
    private delegate bool MonitorCallback(nint monitor, nint dc, ref Rect bounds, nint data);
    [DllImport("user32.dll")] private static extern int GetSystemMetrics(int index);
    [DllImport("user32.dll", SetLastError = true)] private static extern bool EnumDisplayMonitors(nint dc, nint clip, MonitorCallback callback, nint data);
    [DllImport("user32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)] private static extern bool GetMonitorInfoW(nint monitor, ref MonitorInfo info);
    [DllImport("user32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)] private static extern bool EnumDisplayDevicesW(string device, uint number, ref DisplayDevice info, uint flags);
    [DllImport("user32.dll", SetLastError = true)] private static extern nint OpenInputDesktop(uint flags, bool inherit, uint access);
    [DllImport("user32.dll")] private static extern bool CloseDesktop(nint desktop);
    [DllImport("user32.dll")] private static extern nint GetThreadDesktop(uint thread);
    [DllImport("kernel32.dll")] private static extern uint GetCurrentThreadId();
    [DllImport("user32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)] private static extern bool GetUserObjectInformationW(nint handle, int index, StringBuilder value, int size, out int needed);
}
