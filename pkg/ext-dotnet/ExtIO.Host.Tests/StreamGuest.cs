using System.Text.Json.Nodes;
using EXT.IO.Guest;

/// <summary>
/// The guest of the event stream tests, this program with --stream-guest: a stream writes the numbers
/// from 1 to count, then echoes its input until it is stopped, and then writes "bye".
/// </summary>
internal static class StreamGuest
{
    public static JsonObject Descriptor() => (JsonObject)JsonNode.Parse("""
        {"apiVersion": "ext.io.pc/v1", "identity": {"id": "example/streams", "revision": "r1"},
         "contracts": [{"name": "ext.stream", "version": "v2", "operations":
           [{"name": "open"}, {"name": "read"}, {"name": "send"}, {"name": "stop"}, {"name": "close"}]}],
         "reverse": [{"name": "ext.stream.signal", "version": "v2", "operations": [{"name": "ready"}]}]}
        """)!;

    public static int Run()
    {
        using var streams = new EventStreams(Open, new EventStreamOptions { Capacity = 4, MaxItems = 50, Lifetime = "process" });
        new Guest(Descriptor(), new Capability.Router().EventStreams(streams).Handle).ServeStdio();
        return 0;
    }

    private static Action<EventStream> Open(JsonNode? parameters)
    {
        if (parameters is not JsonObject o || o["count"] is not JsonValue v || !v.TryGetValue(out long count))
        {
            throw new RemoteError("invalid", "count is a number");
        }
        return stream =>
        {
            if (count < 0)
            {
                throw new RemoteError("negative", "count is negative");
            }
            for (var i = 1L; i <= count; i++)
            {
                stream.Write(i);
            }
            try
            {
                while (true)
                {
                    stream.Write(stream.Input());
                }
            }
            catch (StreamError e) when (e.Code == "stopped")
            {
                stream.Write("bye");
            }
        };
    }
}
