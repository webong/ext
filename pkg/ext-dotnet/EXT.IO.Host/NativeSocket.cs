using System.Net.Sockets;
using System.Runtime.InteropServices;

namespace EXT.IO.Host;

/// <summary>
/// A second handle of a socket, for the engine to own. A <see cref="Socket"/> cannot give its handle
/// up: disposing one whose handle was taken away never returns.
/// </summary>
internal static unsafe class NativeSocket
{
    private const int ProtocolInfoSize = 628; // WSAPROTOCOL_INFOW
    private const uint OverlappedNoInherit = 0x01 | 0x80;

    /// <summary>The caller closes it with <see cref="Close"/> unless the engine took it.</summary>
    public static nint Duplicate(Socket socket)
    {
        nint copy;
        if (OperatingSystem.IsWindows())
        {
            var info = stackalloc byte[ProtocolInfoSize];
            copy = WSADuplicateSocketW(socket.Handle, (uint)System.Environment.ProcessId, info) == 0
                ? WSASocketW(-1, -1, -1, info, 0, OverlappedNoInherit) : -1;
        }
        else
        {
            copy = dup(checked((int)socket.Handle));
        }
        if (copy == -1) throw new SocketException(Marshal.GetLastPInvokeError());
        return copy;
    }

    public static void Close(nint copy)
    {
        if (OperatingSystem.IsWindows()) _ = closesocket(copy);
        else _ = close((int)copy);
    }

    [DllImport("libc", SetLastError = true)] private static extern int dup(int socket);
    [DllImport("libc")] private static extern int close(int socket);
    [DllImport("ws2_32", SetLastError = true)] private static extern int WSADuplicateSocketW(nint socket, uint process, byte* info);
    [DllImport("ws2_32", SetLastError = true)] private static extern nint WSASocketW(int family, int type, int protocol, byte* info, uint group, uint flags);
    [DllImport("ws2_32")] private static extern int closesocket(nint socket);
}
