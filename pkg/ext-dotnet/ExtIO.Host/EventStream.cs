using System.Text.Json.Nodes;

namespace EXT.IO.Host;

/// <summary>How to talk to a guest about one event stream.</summary>
public sealed record EventStreamOptions
{
    /// <summary>Bounds each call to the guest, at least 2 seconds; one that runs past it ends the session, as any call does.</summary>
    public TimeSpan CallTimeout { get; init; } = TimeSpan.FromSeconds(30);

    /// <summary>How long a read waits for the guest's signal before it asks again.</summary>
    public TimeSpan Poll { get; init; } = TimeSpan.FromSeconds(5);
}

/// <summary>One item of a stream, numbered from 1.</summary>
public sealed record EventStreamItem(long Seq, JsonNode? Value);

/// <summary>
/// What one read brought. <see cref="State"/> is "running", "done", "stopped" or "failed" (with
/// <see cref="Error"/>); the last three come with or after the last item.
/// </summary>
public sealed record EventStreamBatch(IReadOnlyList<EventStreamItem> Items, string State, RemoteException? Error);

/// <summary>
/// What to keep to read a stream on later (<see cref="Host.ResumeStream"/>). A host that stores items
/// keeps the number of the last one it stored as <see cref="After"/>, not the last one read.
/// </summary>
public sealed record EventStreamPosition(string Id, string Lifetime, long After, long Input);

/// <summary>
/// One event stream of a guest (<c>ext.stream/v2</c>, docs/adr-event-streams.md), on the engine's
/// stream object: the engine keeps the position, checks that no item is missing and waits for the
/// guest's signals. <see cref="Host.OpenStream"/> and <see cref="Host.ResumeStream"/> make one. One
/// thread reads; the other methods may be called from any. A failure is a <see cref="HostException"/>,
/// "not_found" when the stream did not survive and "closed" once the session has ended.
/// <see cref="Dispose"/> releases the stream here and leaves it in the guest; <see cref="Close"/> has
/// the guest forget it.
/// </summary>
public sealed class EventStream : IDisposable
{
    private const int Slice = 1000; // a wait in the engine cannot be canceled, so it is cut

    private readonly Host host;
    private readonly ulong handle;
    private volatile bool released;

    internal EventStream(Host host, JsonObject config, EventStreamOptions? options)
    {
        options ??= new EventStreamOptions();
        config["call_timeout_ms"] = (long)options.CallTimeout.TotalMilliseconds;
        config["poll_ms"] = (long)options.Poll.TotalMilliseconds;
        this.host = host;
        handle = host.OpenStreamObject(config);
        try
        {
            if (Call("start")?["error"] is JsonObject refused)
            {
                throw Host.Remote(refused);
            }
        }
        catch
        {
            Dispose();
            throw;
        }
    }

    ~EventStream() => Dispose();

    private JsonNode? Call(string operation, JsonObject? input = null)
    {
        if (released)
        {
            throw new HostException(5, "stream " + operation);
        }
        var answer = host.CallStreamObject(handle, operation, input ?? new JsonObject());
        GC.KeepAlive(this);
        return answer;
    }

    /// <summary>
    /// The items after the last ones read, at most <paramref name="limit"/>, once there are any or the
    /// stream has ended. After <paramref name="timeout"/> (null: as long as it takes) there are none
    /// and the state is "running". After a failure the same read gets the same items.
    /// </summary>
    public EventStreamBatch Read(TimeSpan? timeout = null, int limit = 256, CancellationToken token = default)
    {
        var left = timeout is { } t ? (long)Math.Clamp(Math.Ceiling(t.TotalMilliseconds), 0, long.MaxValue / 2) : long.MaxValue;
        while (true)
        {
            token.ThrowIfCancellationRequested();
            var slice = Math.Min(left, Slice);
            var answer = Call("read", new JsonObject { ["timeout_ms"] = slice, ["limit"] = limit })!.AsObject();
            if (left != long.MaxValue)
            {
                left -= slice;
            }
            var items = answer["items"]!.AsArray();
            var state = answer["state"]!.GetValue<string>();
            if (items.Count == 0 && state == "running" && left > 0)
            {
                continue;
            }
            var read = new List<EventStreamItem>(items.Count);
            foreach (var item in items)
            {
                read.Add(new EventStreamItem(item!["seq"]!.GetValue<long>(), item["value"]?.DeepClone()));
            }
            return new EventStreamBatch(read, state, answer["error"] is JsonObject error ? Host.Remote(error) : null);
        }
    }

    /// <summary>
    /// Every item up to <paramref name="seq"/> is stored, so the guest may forget them; it is told with
    /// the next read. The guest stops producing once it keeps as many items as it allows, so a host
    /// that never acknowledges stalls the work.
    /// </summary>
    public void Ack(long seq) => Call("ack", new JsonObject { ["seq"] = seq });

    /// <summary>
    /// Every item to the end of the stream. One is acknowledged when the next is asked for, so store it
    /// in the loop. A failed stream throws its <see cref="RemoteException"/> after its last item.
    /// </summary>
    public IEnumerable<EventStreamItem> ReadAll(CancellationToken token = default)
    {
        while (true)
        {
            var batch = Read(token: token);
            foreach (var item in batch.Items)
            {
                yield return item;
                Ack(item.Seq);
            }
            if (batch.Error is not null)
            {
                throw batch.Error;
            }
            if (batch.State != "running")
            {
                yield break;
            }
        }
    }

    /// <summary>
    /// Gives the work one input. "capacity": the guest's queue is full; "sequence": the work has ended.
    /// After any other failure, sending the same value again has no second effect.
    /// </summary>
    public void Send(JsonNode? value) => Call("send", new JsonObject { ["value"] = value?.DeepClone() });

    /// <summary>Asks the work to end; what it still produces is read as before.</summary>
    public void Stop() => Call("stop");

    /// <summary>Where this host is in the stream.</summary>
    public EventStreamPosition Position()
    {
        var at = Call("position")!;
        return new EventStreamPosition(at["id"]!.GetValue<string>(), at["lifetime"]!.GetValue<string>(),
            at["after"]!.GetValue<long>(), at["input"]!.GetValue<long>());
    }

    /// <summary>Has the guest forget the stream, stopping its work, and releases it here.</summary>
    public void Close()
    {
        try
        {
            Call("close");
        }
        finally
        {
            Dispose();
        }
    }

    /// <summary>Releases the stream here; a read in progress ends with "closed". Again is harmless.</summary>
    public void Dispose()
    {
        released = true;
        host?.ReleaseStreamObject(handle);
        GC.SuppressFinalize(this);
    }
}
