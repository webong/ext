using System.Net.Sockets;
using System.Text.Json;
using System.Text.Json.Nodes;
using EXT.IO.Host;

namespace Webong.Ext.Desktop.Windows;

/// <summary>
/// The desktop guest inside a VM, over the VM's socket. The engine (<c>ExtIO.Host</c>) hosts it, so what
/// it sends is checked and bounded there; this adds what the desktop contracts say about errors.
/// </summary>
internal sealed class DesktopGuest : IDisposable
{
    // The engine the package carries, sealed with it, before any the environment names.
    private static readonly Lazy<Engine> engine = new(() =>
    {
        var carried = Path.Combine(AppContext.BaseDirectory, "ext_pledge_host.dll");
        return new Engine(File.Exists(carried) ? carried : null);
    });

    private readonly Host host;

    public bool IsOpen => !host.Disposed && host.State == "ready";

    /// <summary>
    /// Takes over <paramref name="socket"/> and greets the guest. The VM came from the caller's own image,
    /// so whatever guest it runs is the one that was asked for.
    /// </summary>
    public DesktopGuest(Socket socket, long timeoutMs)
    {
        try
        {
            host = engine.Value.Socket(socket, ownClock: true);
        }
        catch (Exception error)
        {
            socket.Dispose();
            if (error is DllNotFoundException)
                throw new DesktopException(DesktopErrorCode.Unavailable, "ext_pledge_host.dll is not beside the guest");
            throw Failed(error);
        }
        try
        {
            host.Start(Bounded(timeoutMs));
        }
        catch (Exception error)
        {
            host.Dispose();
            throw Failed(error);
        }
    }

    /// <summary>Makes one call and returns its answer. A guest that has not answered in time has ended.</summary>
    public string Call(string contract, string operation, string request, long timeoutMs)
    {
        try
        {
            if (host.Call(contract, "v1", operation, JsonNode.Parse(request), Bounded(timeoutMs)) is JsonObject answer)
                return answer.ToJsonString();
        }
        catch (Exception error)
        {
            throw Failed(error);
        }
        host.Close();
        throw Broken();
    }

    /// <summary>Ends the session, and a call that is waiting.</summary>
    public void Dispose() => host.Dispose();

    private static TimeSpan Bounded(long timeoutMs) => TimeSpan.FromMilliseconds(Math.Clamp(timeoutMs, 1, uint.MaxValue));

    private static DesktopException Broken() => new(DesktopErrorCode.Unavailable, "the desktop's VM broke the protocol");

    /// <summary>What the engine or the guest reported. A code outside the contract's becomes <c>unavailable</c>.</summary>
    private static DesktopException Failed(Exception error) => error switch
    {
        RemoteException remote => new DesktopException(DesktopException.Of(remote.ErrorCode), remote.Message),
        HostException { Status: "timeout" } => new DesktopException(DesktopErrorCode.Timeout, "the desktop did not answer and was ended"),
        HostException { Status: "unsupported" } => new DesktopException(DesktopErrorCode.Unsupported, "the desktop's VM does not serve this operation"),
        HostException { Status: "invalid" or "mismatch" or "protocol" } or JsonException => Broken(),
        _ => new DesktopException(DesktopErrorCode.Unavailable, "the desktop's VM is gone"),
    };
}
