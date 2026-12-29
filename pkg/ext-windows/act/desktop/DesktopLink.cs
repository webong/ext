using System.Net.Sockets;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace Webong.Ext.Desktop.Windows;

/// <summary>
/// The provider's connection to the desktop guest inside a VM: <c>ext.io.pc/v1</c> JSON lines over the
/// VM's socket, one call at a time. What the VM sends is untrusted, so frames are bounded and an answer
/// that does not come in time ends the link, since the next call would read it as its own.
/// </summary>
public sealed class DesktopLink : IDisposable
{
    internal const int MaxFrameBytes = 24 << 20;

    private readonly Socket socket;
    private readonly object gate = new();
    private readonly Dictionary<(string Contract, string Operation), string> surfaces = [];
    private readonly JsonNode plugin;
    private byte[] buffer = new byte[1 << 16];
    private int filled;
    private long count;
    private volatile bool open = true;

    public bool IsOpen => open;

    /// <summary>Takes <paramref name="socket"/> and greets the guest.</summary>
    public DesktopLink(Socket socket, long timeoutMs)
    {
        this.socket = socket;
        try
        {
            socket.Blocking = false;
            var hello = Exchange(new JsonObject { ["operation"] = "session.hello" }, "hello", timeoutMs)["payload"];
            plugin = hello!["identity"]!.DeepClone();
            foreach (var contract in hello["contracts"]!.AsArray())
                foreach (var operation in contract!["operations"]!.AsArray())
                    surfaces[(contract["name"]!.GetValue<string>(), operation!["name"]!.GetValue<string>())] =
                        operation["surface"]?.GetValue<string>() ?? "";
        }
        catch (Exception error)
        {
            Dispose();
            if (error is DesktopException) throw;
            throw new DesktopException(DesktopErrorCode.Unavailable, "the desktop's VM runs no Ext guest");
        }
    }

    /// <summary>
    /// Makes one call and returns its payload. The guest gets less time than the caller, so that a call
    /// that runs out of it is still answered.
    /// </summary>
    public JsonObject Call(string contract, string operation, JsonObject payload, long timeoutMs)
    {
        lock (gate)
        {
            if (!open) throw Gone();
            if (!surfaces.TryGetValue((contract, operation), out var surface))
                throw new DesktopException(DesktopErrorCode.Unsupported, "the desktop's VM does not serve this operation");
            payload = payload.DeepClone().AsObject();
            long left = Math.Max(1, timeoutMs - 500);
            // A timeout out of range stays as it is, for the guest to refuse.
            if (payload["timeout_ms"] is JsonValue value && Whole(value) is { } asked && asked > left && asked <= DesktopWire.MaxTimeoutMs)
                payload["timeout_ms"] = left;
            string id = $"c{++count}";
            var reply = Exchange(new JsonObject
            {
                ["plugin"] = plugin.DeepClone(),
                ["contract"] = new JsonObject { ["name"] = contract, ["version"] = "v1" },
                ["operation"] = operation,
                ["surface"] = surface,
                ["payload"] = payload,
            }, id, timeoutMs);
            if (reply["error"] is JsonObject error) throw Refused(error);
            if (reply["payload"] is JsonObject answer) return answer;
            Dispose();
            throw Broken();
        }
    }

    public void Dispose()
    {
        open = false;
        socket.Dispose();
    }

    private static long? Whole(JsonValue value) =>
        value.TryGetValue(out long whole) ? whole : value.TryGetValue(out int small) ? small : null;

    private static DesktopException Gone() => new(DesktopErrorCode.Unavailable, "the desktop's VM is gone");
    private static DesktopException Broken() => new(DesktopErrorCode.Unavailable, "the desktop's VM broke the protocol");

    /// <summary>What the guest reported. A code outside the contract's becomes <c>unavailable</c>.</summary>
    private static DesktopException Refused(JsonObject error)
    {
        string Text(string name) => error[name] is JsonValue value && value.TryGetValue(out string? text) ? text : "";
        var code = Text("code");
        return new DesktopException(
            DesktopWire.ValidErrorCodes.Contains(code) ? Enum.Parse<DesktopErrorCode>(code, ignoreCase: true) : DesktopErrorCode.Unavailable,
            Text("message"));
    }

    private JsonObject Exchange(JsonObject request, string id, long timeoutMs)
    {
        request["apiVersion"] = "ext.io.pc/v1";
        request["id"] = id;
        // The VM's clock is its own, so the deadline says nothing here; the timeout in the payload does.
        request["deadline"] = "9999-12-31T23:59:59Z";
        long deadline = Environment.TickCount64 + Math.Max(1, timeoutMs);
        try
        {
            Send([.. JsonSerializer.SerializeToUtf8Bytes(request), (byte)'\n'], deadline);
            var line = Receive(deadline);
            if (JsonNode.Parse(line) is JsonObject reply && reply["id"] is JsonValue got && got.TryGetValue(out string? name) && name == id)
                return reply;
            throw Broken();
        }
        catch (Exception error)
        {
            Dispose();
            throw error switch
            {
                DesktopException => error,
                JsonException => Broken(),
                _ => Gone(),
            };
        }
    }

    private void Ready(SelectMode mode, long deadline)
    {
        long left = deadline - Environment.TickCount64;
        if (left <= 0 || !socket.Poll((int)Math.Min(left * 1000, int.MaxValue), mode))
            if (deadline - Environment.TickCount64 <= 0)
                throw new DesktopException(DesktopErrorCode.Timeout, "the desktop did not answer and was ended");
    }

    private void Send(byte[] frame, long deadline)
    {
        for (int sent = 0; sent < frame.Length;)
        {
            Ready(SelectMode.SelectWrite, deadline);
            sent += socket.Send(frame, sent, frame.Length - sent, SocketFlags.None, out var error);
            if (error is not (SocketError.Success or SocketError.WouldBlock)) throw Gone();
        }
    }

    private byte[] Receive(long deadline)
    {
        for (int searched = 0; ;)
        {
            int end = Array.IndexOf(buffer, (byte)'\n', searched, filled - searched);
            if (end >= 0)
            {
                var line = buffer[..end];
                filled -= end + 1;
                Array.Copy(buffer, end + 1, buffer, 0, filled);
                return line;
            }
            searched = filled;
            if (filled > MaxFrameBytes) throw new DesktopException(DesktopErrorCode.Limit, "the desktop's answer is too large");
            if (filled == buffer.Length) Array.Resize(ref buffer, buffer.Length * 2);
            Ready(SelectMode.SelectRead, deadline);
            int got = socket.Receive(buffer, filled, buffer.Length - filled, SocketFlags.None, out var error);
            if (error == SocketError.WouldBlock) continue;
            if (got <= 0 || error != SocketError.Success) throw Gone();
            filled += got;
        }
    }
}
