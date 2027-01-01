// Event streams (ext.stream/v2, docs/adr-event-streams.md): streams of numbered items that are kept
// until the host acknowledges them, so neither a slow host nor a lost answer loses one, and that
// take input and a stop from the host.
//
//     using var streams = new EventStreams(parameters => stream =>   // on a thread of its own
//     {
//         foreach (var line in File.ReadLines((string)parameters!["path"]!)) stream.Write(line);
//     });
//     Guest.ServeStdio("plugin.json", new Capability.Router().EventStreams(streams).Handle);
//
// The descriptor lists the contract's five operations (open, read, send, stop, close) and, under
// "reverse", "ready" of ext.stream.signal/v2: the guest then tells the host at once when a stream has
// something, and the host need not wait inside it.
using System.Diagnostics;
using System.Security.Cryptography;
using System.Text.Json.Nodes;

namespace EXT.IO.Guest;

/// <summary>
/// Why a stream's write or input did not happen. <see cref="Code"/> is <c>closed</c> (the host closed
/// the stream or its work has ended: return from the work), <c>stopped</c> (the host asked the work
/// to stop and no input is left), or, after a timeout, <c>full</c> or <c>empty</c>. The first two may
/// be left to end the work.
/// </summary>
public sealed class StreamError : Exception
{
    public string Code { get; }

    internal StreamError(string code, string message) : base(message) => Code = code;
}

/// <summary>What a guest's event streams keep and who may use them.</summary>
public sealed record EventStreamOptions
{
    /// <summary>The streams open at once. A finished one counts until the host closes it.</summary>
    public int Capacity { get; init; } = 16;

    /// <summary>The items one stream keeps for the host; at the limit its work waits.</summary>
    public int MaxItems { get; init; } = 1024;

    /// <summary>The inputs one stream keeps for its work; beyond them the host is told <c>busy</c>.</summary>
    public int MaxInputs { get; init; } = 64;

    /// <summary>The bytes of the items, and of the inputs, that one stream keeps.</summary>
    public int MaxBytes { get; init; } = 4 << 20;

    /// <summary>What the streams outlive: <c>session</c>, <c>process</c> (the guest can be reached again) or <c>durable</c>.</summary>
    public string Lifetime { get; init; } = "session";

    /// <summary>
    /// The subject a call acts for, from what the host vouches for; only the scope that opened a
    /// stream reaches it. Without one, every call is the one host's.
    /// </summary>
    public Func<CallInfo?, string>? Scope { get; init; }
}

/// <summary>The work's side of one stream. Its methods may be called from any thread until the work returns.</summary>
public sealed class EventStream
{
    internal readonly object Gate = new();
    internal readonly string Scope;
    internal readonly ValueQueue Items = new();  // what the host has not acknowledged
    internal readonly ValueQueue Inputs = new();
    internal long Last;                          // the number of the newest item
    internal long LastInput;                     // the number of the newest input taken from the host
    internal string State = "running";
    internal JsonObject? Error;
    internal bool Closed;
    internal bool Hungry;                        // the host read to the end: the next change is worth a signal
    internal Frames.Link? Link;
    readonly EventStreamOptions options;
    readonly CancellationTokenSource stop = new();
    bool stopping;

    /// <summary>What the host names the stream by.</summary>
    public string Id { get; } = Convert.ToHexString(RandomNumberGenerator.GetBytes(24)).ToLowerInvariant();

    /// <summary>
    /// Canceled once the host stops or closes the stream, for work that waits in something else. What
    /// is registered on it runs on the thread that serves the host, so it must return promptly.
    /// </summary>
    public CancellationToken Stopping => stop.Token;

    internal EventStream(EventStreamOptions options, string scope, Frames.Link? link)
    {
        this.options = options;
        Scope = scope;
        Link = link;
    }

    /// <summary>
    /// Adds one item: any JSON value of at most 1 MiB and 60 levels. While the stream keeps as many
    /// items as it may, this waits for the host to acknowledge some, so the work slows to the host's
    /// pace; after <paramref name="timeout"/> (null: as long as it takes) it throws
    /// <see cref="StreamError"/> <c>full</c>, with nothing added. A stopped stream may still be written
    /// to. <c>closed</c> says that nobody will read it. A value JSON cannot carry is an
    /// <see cref="ArgumentException"/>.
    /// </summary>
    public void Write(JsonNode? value, TimeSpan? timeout = null)
    {
        var (node, size) = Encoded(value);
        var wait = new Wait(timeout);
        bool signal;
        lock (Gate)
        {
            while (true)
            {
                if (Closed || State != "running") throw new StreamError("closed", "the stream is closed");
                if (Items.Fits(size, options.MaxItems, options.MaxBytes)) break;
                if (!wait.On(Gate)) throw new StreamError("full", "the host has not acknowledged the stream's items");
            }
            Items.Add(node, size);
            Last++;
            signal = News();
        }
        if (signal) Signal();
    }

    /// <summary>
    /// Takes the next value the host sent, waiting <paramref name="timeout"/> for one (null: as long as
    /// it takes). Throws <see cref="StreamError"/>: <c>empty</c> when none came, <c>stopped</c> when none
    /// is left and the host asked the work to stop, <c>closed</c> after a close.
    /// </summary>
    public JsonNode? Input(TimeSpan? timeout = null)
    {
        var wait = new Wait(timeout);
        lock (Gate)
        {
            while (true)
            {
                if (Closed) throw new StreamError("closed", "the stream is closed");
                if (Inputs.Count > 0) return Inputs.Take();
                if (stopping) throw new StreamError("stopped", "the host stopped the stream");
                if (!wait.On(Gate)) throw new StreamError("empty", "no input");
            }
        }
    }

    internal long Forgotten => Last - Items.Count;

    /// <summary>
    /// The value as the host will read it, with its size as compact JSON. It is read inside the four
    /// levels of a read's answer (payload, items, item, value), which count to the wire's 64.
    /// </summary>
    internal static (JsonNode? Value, int Size) Encoded(JsonNode? value)
    {
        try
        {
            var size = Wire.Utf8Size(value);
            if (size > EventStreams.MaxBatchBytes) throw new ArgumentException("a stream value is at most 1 MiB of JSON");
            var data = Wire.Encode(value);
            var frame = new byte[data.Length + 8];
            frame.AsSpan(0, 4).Fill((byte)'[');
            data.CopyTo(frame, 4);
            frame.AsSpan(data.Length + 4).Fill((byte)']');
            var holder = Wire.Decode(frame)![0]![0]![0]!.AsArray();
            var copy = holder[0];
            holder.Clear();
            return (copy, size);
        }
        catch (Exception e) when (e is EncodeError or ProtocolError)
        {
            throw new ArgumentException("not a value the wire can carry: " + e.Message);
        }
    }

    // Under the lock: wakes who waits, and says whether the host should hear of it.
    bool News()
    {
        Monitor.PulseAll(Gate);
        var signal = Hungry && !Closed;
        Hungry = false;
        return signal;
    }

    // A hint: when it is lost, the host asks on its timer.
    void Signal() => Link?.Signal("ext.stream.signal", "v2", "ready", new JsonObject { ["id"] = Id });

    internal void Finish(string? state, JsonObject? error)
    {
        bool signal;
        lock (Gate)
        {
            State = state ?? (stopping ? "stopped" : "done");
            Error = error;
            signal = News();
        }
        if (signal) Signal();
    }

    internal void Stop(bool close)
    {
        bool first;
        lock (Gate)
        {
            first = !stopping && State == "running";
            stopping = true;
            Closed |= close;
            Monitor.PulseAll(Gate);
        }
        if (!first) return;
        try
        {
            stop.Cancel();
        }
        catch (AggregateException)
        {
            // The work's own callbacks failed; the stop still counts.
        }
    }

    /// <summary>What is left of a timeout, on the monotonic clock.</summary>
    internal readonly struct Wait(TimeSpan? timeout)
    {
        readonly long start = Stopwatch.GetTimestamp();

        /// <summary>Waits on a held gate for a change; false once the time is up.</summary>
        public bool On(object gate)
        {
            if (timeout is not { } limit)
            {
                Monitor.Wait(gate);
                return true;
            }
            var left = limit - Stopwatch.GetElapsedTime(start);
            if (left <= TimeSpan.Zero) return false;
            Monitor.Wait(gate, (int)Math.Min(Math.Ceiling(left.TotalMilliseconds), int.MaxValue));
            return true;
        }
    }

    /// <summary>Values with their total size, first in first out.</summary>
    internal sealed class ValueQueue
    {
        readonly Queue<(JsonNode? Value, int Size)> values = new();
        long size;

        public int Count => values.Count;

        public IEnumerable<(JsonNode? Value, int Size)> From(long skip) => values.Skip((int)skip);

        public void Add(JsonNode? value, int bytes)
        {
            values.Enqueue((value, bytes));
            size += bytes;
        }

        public JsonNode? Take()
        {
            var (value, bytes) = values.Dequeue();
            size -= bytes;
            return value;
        }

        // The first always fits, as one is bounded alone.
        public bool Fits(int bytes, int count, long most) => values.Count == 0 || (values.Count < count && size + bytes <= most);
    }
}

/// <summary>
/// A guest's event streams. <c>open</c> checks the parameters the host sent and returns the work, which
/// runs on a thread of its own; a <see cref="RemoteError"/> it throws reaches the host.
///
/// A stream ends when its work returns: <c>done</c>, or <c>stopped</c> if the host asked. When the work
/// throws <see cref="RemoteError"/> it is <c>failed</c> with that code and message; any other exception
/// is reported only as <c>failed</c>, since its text may be private.
///
/// Dispose of the set when the guest is done: that stops the work.
/// </summary>
public sealed class EventStreams : IDisposable
{
    public const int MaxItems = 256;
    public const int MaxBatchBytes = 1 << 20;
    public const int MaxWaitMilliseconds = 1000;

    readonly Func<JsonNode?, Action<EventStream>> open;
    readonly EventStreamOptions options;
    readonly object gate = new(); // taken before a stream's own
    readonly Dictionary<string, EventStream> streams = new();
    readonly HashSet<Thread> threads = new();
    int opening;
    bool closed;

    public EventStreams(Func<JsonNode?, Action<EventStream>> open, EventStreamOptions? options = null)
    {
        this.open = open ?? throw new ArgumentNullException(nameof(open));
        this.options = options ??= new EventStreamOptions();
        if (options.Capacity is < 1 or > 1024 || options.MaxItems < 1 || options.MaxInputs < 1 || options.MaxBytes < MaxBatchBytes)
        {
            throw new ArgumentException("the bounds are out of range");
        }
        if (options.Lifetime is not ("session" or "process" or "durable"))
        {
            throw new ArgumentException("Lifetime is session, process or durable");
        }
    }

    /// <summary>Answers one operation of the contract for the call being handled.</summary>
    public JsonNode Handle(string operation, JsonNode? payload)
    {
        var call = Guest.CurrentCall;
        var scope = options.Scope is null ? "host" : options.Scope(call);
        if (string.IsNullOrEmpty(scope)) throw new RemoteError("denied", "stream access denied");
        var link = call?.Link;
        switch (operation)
        {
            case "open":
                return Open(Fields(payload, "parameters"), scope, link);
            case "read":
                return Read(Fields(payload, "id", "after", "ack", "limit", "wait_ms"), scope, link);
            case "send":
                return Send(Fields(payload, "id", "input", "value"), scope, link);
            case "stop":
                Find(Fields(payload, "id"), scope, link)!.Stop(close: false);
                return new JsonObject();
            case "close":
                if (Find(Fields(payload, "id"), scope, link, forget: true) is { } stream) stream.Stop(close: true);
                return new JsonObject();
            default:
                throw new RemoteError("unsupported", "operation is not implemented");
        }
    }

    /// <summary>The threads whose work has not ended.</summary>
    internal int Working
    {
        get
        {
            lock (gate) return threads.Count;
        }
    }

    static RemoteError Invalid() => new("invalid", "invalid stream request");

    static JsonObject Fields(JsonNode? payload, params string[] allowed) =>
        Wire.OnlyKeys(payload, allowed) ? (JsonObject)payload! : throw Invalid();

    static long Number(JsonObject payload, string name)
    {
        if (!payload.TryGetPropertyValue(name, out var node)) return 0;
        return Wire.AsInteger(node) is { } n && n >= 0 && n <= long.MaxValue ? (long)n : throw Invalid();
    }

    JsonObject Open(JsonObject payload, string scope, Frames.Link? link)
    {
        if (!payload.TryGetPropertyValue("parameters", out var parameters)) throw Invalid();
        lock (gate)
        {
            if (closed) throw new RemoteError("closed", "the guest is closing");
            if (streams.Count + opening >= options.Capacity) throw new RemoteError("busy", "too many streams are open");
            opening++;
        }
        EventStream? stream = null;
        Thread? thread = null;
        try
        {
            payload.Remove("parameters"); // detached, so free to keep
            var work = open(parameters) ?? throw new InvalidOperationException("open must return the stream's work");
            stream = new EventStream(options, scope, link);
            thread = new Thread(() => Run(stream, work)) { IsBackground = true, Name = "ext-stream" };
        }
        finally
        {
            lock (gate)
            {
                opening--;
                if (thread is not null && !closed)
                {
                    thread.Start();
                    streams.Add(stream!.Id, stream);
                    threads.Add(thread);
                }
                else
                {
                    thread = null;
                }
            }
        }
        if (thread is null) throw new RemoteError("closed", "the guest is closing");
        return new JsonObject { ["id"] = stream!.Id, ["lifetime"] = options.Lifetime };
    }

    void Run(EventStream stream, Action<EventStream> work)
    {
        string? state = null;
        JsonObject? error = null;
        try
        {
            work(stream);
        }
        catch (StreamError e) when (e.Code is "stopped" or "closed")
        {
            state = "stopped";
        }
        catch (OperationCanceledException) when (stream.Stopping.IsCancellationRequested)
        {
            state = "stopped";
        }
        catch (RemoteError e)
        {
            (state, error) = ("failed", e.ToWire());
        }
        catch (Exception)
        {
            (state, error) = ("failed", new JsonObject { ["code"] = "failed", ["message"] = "the stream's work failed" });
        }
        stream.Finish(state, error);
        lock (gate) threads.Remove(Thread.CurrentThread);
    }

    /// <summary>The stream a request names; null only when <paramref name="forget"/> finds it gone already.</summary>
    EventStream? Find(JsonObject payload, string scope, Frames.Link? link, bool forget = false)
    {
        var id = Wire.AsString(payload["id"]);
        if (id is null || id.Length is < 1 or > 64) throw Invalid();
        lock (gate)
        {
            if (!streams.TryGetValue(id, out var stream)) return forget ? null : throw NotFound();
            if (stream.Scope != scope) throw new RemoteError("denied", "stream access denied");
            if (forget) streams.Remove(id);
            if (link is not null) stream.Link = link; // the session that asks is the one to signal
            return stream;
        }
    }

    static RemoteError NotFound() => new("not_found", "no such stream");

    JsonObject Read(JsonObject payload, string scope, Frames.Link? link)
    {
        long after = Number(payload, "after"), ack = Number(payload, "ack"), limit = Number(payload, "limit"), ms = Number(payload, "wait_ms");
        if (ack > after || limit is < 1 or > MaxItems || ms > MaxWaitMilliseconds) throw Invalid();
        var wait = new EventStream.Wait(TimeSpan.FromMilliseconds(ms));
        var stream = Find(payload, scope, link)!;
        lock (stream.Gate)
        {
            if (after > stream.Last) throw Invalid();
            if (after < stream.Forgotten) throw Stale();
            if (ack > stream.Forgotten)
            {
                while (ack > stream.Forgotten) stream.Items.Take();
                Monitor.PulseAll(stream.Gate); // the work may be waiting for the room
            }
            while (!stream.Closed && stream.Last <= after && stream.State == "running" && wait.On(stream.Gate)) { }
            if (stream.Closed) throw NotFound();
            if (after < stream.Forgotten) throw Stale();
            var items = new JsonArray();
            var size = 0;
            foreach (var (value, bytes) in stream.Items.From(after - stream.Forgotten))
            {
                if (items.Count == limit || (items.Count > 0 && size + bytes > MaxBatchBytes)) break;
                size += bytes;
                items.Add((JsonNode)new JsonObject { ["seq"] = after + items.Count + 1, ["value"] = value?.DeepClone() });
            }
            var batch = new JsonObject { ["items"] = items, ["state"] = "running" };
            if (after + items.Count == stream.Last)
            {
                batch["state"] = stream.State;
                if (stream.Error is not null) batch["error"] = stream.Error.DeepClone();
                stream.Hungry = stream.State == "running";
            }
            return batch;
        }
    }

    static RemoteError Stale() => new("stale", "the position was acknowledged and forgotten");

    JsonObject Send(JsonObject payload, string scope, Frames.Link? link)
    {
        var number = Number(payload, "input");
        if (number < 1 || !payload.TryGetPropertyValue("value", out var value)) throw Invalid();
        int size;
        try
        {
            (value, size) = EventStream.Encoded(value);
        }
        catch (ArgumentException)
        {
            throw Invalid();
        }
        var stream = Find(payload, scope, link)!;
        lock (stream.Gate)
        {
            if (stream.Closed) throw NotFound();
            if (number <= stream.LastInput) return new JsonObject(); // taken already: its answer was lost
            if (number != stream.LastInput + 1) throw Invalid();
            if (stream.State != "running") throw new RemoteError("stale", "the work has ended");
            if (!stream.Inputs.Fits(size, options.MaxInputs, options.MaxBytes)) throw new RemoteError("busy", "the stream's input is full");
            stream.Inputs.Add(value, size);
            stream.LastInput = number;
            Monitor.PulseAll(stream.Gate);
        }
        return new JsonObject();
    }

    /// <summary>
    /// Closes every stream, refuses new ones, and waits up to <paramref name="timeout"/> for the work to
    /// end. Returns whether it did; what is left runs on background threads.
    /// </summary>
    public bool Close(TimeSpan timeout)
    {
        EventStream[] open;
        Thread[] running;
        lock (gate)
        {
            closed = true;
            open = streams.Values.ToArray();
            streams.Clear();
            running = threads.Where(t => t != Thread.CurrentThread).ToArray();
        }
        foreach (var stream in open) stream.Stop(close: true);
        var start = Stopwatch.GetTimestamp();
        foreach (var thread in running)
        {
            var left = timeout - Stopwatch.GetElapsedTime(start);
            if (!thread.Join(left > TimeSpan.Zero ? left : TimeSpan.Zero)) return false;
        }
        return true;
    }

    /// <summary><see cref="Close"/>, waiting up to five seconds.</summary>
    public void Dispose() => Close(TimeSpan.FromSeconds(5));
}
