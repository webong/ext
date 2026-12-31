// The guest's event streams: the shared cases every implementation runs
// (lib/pledge/testdata/v1/stream-cases.json), through Guest.Invoke, then the threads.
using System.Collections.Concurrent;
using System.Text;
using System.Text.Json.Nodes;
using EXT.IO.Guest;

static class EventStreamsTests
{
    static readonly TimeSpan Soon = TimeSpan.FromSeconds(10);
    static readonly JsonObject Descriptor = (JsonObject)JsonNode.Parse("""
        {"apiVersion": "ext.io.pc/v1", "identity": {"id": "p", "revision": "1"},
         "contracts": [{"name": "ext.stream", "version": "v2", "operations":
           [{"name": "open"}, {"name": "read"}, {"name": "send"}, {"name": "stop"}, {"name": "close"}]}],
         "reverse": [{"name": "ext.stream.signal", "version": "v2", "operations": [{"name": "ready"}]}]}
        """)!;

    static void Check(bool condition, string what)
    {
        if (!condition) throw new Exception(what);
    }

    /// <summary>One set of streams and the connection its signals go to.</summary>
    sealed class Session : IDisposable
    {
        readonly MemoryStream output = new();
        readonly Frames.Link link;
        readonly Guest guest;
        public readonly EventStreams Streams;
        public string Scope = "host";

        public Session(Func<JsonNode?, Action<EventStream>> open, EventStreamOptions? options = null)
        {
            Streams = new EventStreams(open, (options ?? new EventStreamOptions()) with { Scope = _ => Scope });
            guest = new Guest(Descriptor, new Capability.Router().EventStreams(Streams).Handle);
            link = new Frames.Link(new MemoryStream(), output);
        }

        public (JsonNode? Payload, string? Error) Call(string operation, JsonNode? payload)
        {
            var response = guest.Invoke(new JsonObject
            {
                ["apiVersion"] = "ext.io.pc/v1", ["id"] = "1", ["plugin"] = new JsonObject { ["id"] = "p", ["revision"] = "1" },
                ["contract"] = new JsonObject { ["name"] = "ext.stream", ["version"] = "v2" }, ["operation"] = operation,
                ["deadline"] = "2099-01-01T00:00:00Z", ["payload"] = payload?.DeepClone(),
            }, link);
            return (response["payload"], response["error"]?["code"]?.GetValue<string>());
        }

        public string Open(JsonNode? parameters = null) =>
            Call("open", new JsonObject { ["parameters"] = parameters }).Payload!["id"]!.GetValue<string>();

        public JsonObject Read(string id, long after = 0, long ack = 0, int limit = 256, int wait = 1000)
        {
            var (payload, error) = Call("read", new JsonObject { ["id"] = id, ["after"] = after, ["ack"] = ack, ["limit"] = limit, ["wait_ms"] = wait });
            return error is null ? payload!.AsObject() : throw new Exception("read: " + error);
        }

        /// <summary>The frames sent since the last look.</summary>
        public string[] Sent()
        {
            var lines = Encoding.UTF8.GetString(output.ToArray()).Split('\n', StringSplitOptions.RemoveEmptyEntries);
            output.SetLength(0);
            return lines;
        }

        public void Dispose() => Check(Streams.Close(Soon), "work is left");
    }

    static string Refused(Action f)
    {
        try
        {
            f();
        }
        catch (StreamError e)
        {
            return e.Code;
        }
        return "";
    }

    /// <summary>Work the test drives.</summary>
    sealed class Work
    {
        public readonly TaskCompletionSource<EventStream> Stream = new();
        public readonly TaskCompletionSource<JsonNode?> End = new();
    }

    static void Case(JsonNode kase)
    {
        var o = kase["options"];
        int Option(string name, int other) => o?[name]?.GetValue<int>() ?? other;
        Work? opened = null;
        using var session = new Session(_ =>
        {
            var work = opened = new Work();
            return stream =>
            {
                work.Stream.SetResult(stream);
                if (work.End.Task.Result is { } error) throw new RemoteError(error["code"]!.GetValue<string>(), error["message"]!.GetValue<string>());
            };
        }, new EventStreamOptions
        {
            Capacity = Option("capacity", 8), MaxItems = Option("max_items", 1024), MaxInputs = Option("max_inputs", 64),
            MaxBytes = Option("max_bytes", 4 << 20), Lifetime = o?["lifetime"]?.GetValue<string>() ?? "session",
        });
        var ids = new Dictionary<string, string>();
        var driven = new Dictionary<string, Work>();
        var steps = kase["steps"]!.AsArray();
        for (var i = 0; i < steps.Count; i++)
        {
            var step = steps[i]!.AsObject();
            var where = $"{kase["name"]}, step {i}: {step.ToJsonString()}";
            void Same(JsonNode? got, JsonNode? want) => Check(JsonNode.DeepEquals(got, want), $"{where}: {got?.ToJsonString() ?? "null"}");
            Work Of() => driven[step["stream"]?.GetValue<string>() ?? ""];
            EventStream Stream() => Of().Stream.Task.Result;
            if (step["call"] is { } call)
            {
                var payload = step["payload"]?.DeepClone();
                if (payload is JsonObject p && p["id"] is JsonValue v && v.TryGetValue(out string? name) && ids.TryGetValue(name, out var id)) p["id"] = id;
                session.Scope = step["scope"]?.GetValue<string>() ?? "host";
                var (answer, error) = session.Call(call.GetValue<string>(), payload);
                Same(error, step["error"]);
                if (error is not null) continue;
                if (call.GetValue<string>() == "open")
                {
                    var alias = step["as"]?.GetValue<string>();
                    ids["$" + (alias ?? "id")] = answer!["id"]!.GetValue<string>();
                    driven[alias ?? ""] = opened!;
                    opened!.Stream.Task.Wait(Soon);
                    answer.AsObject().Remove("id");
                }
                Same(answer, step["response"]);
            }
            else if (step.ContainsKey("write"))
            {
                var want = step.ContainsKey("full") ? "full" : step.ContainsKey("closed") ? "closed" : "";
                Same(Refused(() => Stream().Write(step["write"], TimeSpan.Zero)), want);
            }
            else if (step.ContainsKey("finish"))
            {
                var working = session.Streams.Working;
                Of().End.SetResult(step["finish"]);
                Check(SpinWait.SpinUntil(() => session.Streams.Working < working, Soon), where); // its signal is sent
            }
            else if (step.ContainsKey("input"))
            {
                Same(Stream().Input(TimeSpan.Zero), step["input"]);
            }
            else if (step.ContainsKey("input_empty"))
            {
                Same(Refused(() => Stream().Input(TimeSpan.Zero)), "empty");
            }
            else if (step["stopping"] is { } stopping)
            {
                Same(Stream().Stopping.IsCancellationRequested, stopping);
            }
            else if (step["ready"] is { } ready)
            {
                var sent = session.Sent();
                Check(sent.All(f => f.Contains("\"operation\":\"ready\"")), where);
                Same(sent.Length, ready);
            }
            else
            {
                throw new Exception("an unknown " + where);
            }
        }
        foreach (var work in driven.Values) work.End.TrySetResult(null);
    }

    public static void Run(Action<string, Action> test, JsonNode fixture)
    {
        test("event streams: the shared cases", () =>
        {
            var cases = fixture["cases"]!.AsArray();
            Check(cases.Count > 0, "no cases");
            foreach (var kase in cases) Case(kase!);
        });

        test("event streams: a writer waits for the host", () =>
        {
            var at = 0;
            using var session = new Session(p => stream =>
            {
                for (var i = 1; i <= p!.GetValue<int>(); i++)
                {
                    stream.Write(i);
                    Volatile.Write(ref at, i);
                }
            }, new EventStreamOptions { MaxItems = 10 });
            var id = session.Open(2000);
            long seen = 0;
            string state;
            do
            {
                var batch = session.Read(id, seen, seen, 7);
                foreach (var item in batch["items"]!.AsArray())
                {
                    seen++;
                    Check(item!["seq"]!.GetValue<long>() == seen && item["value"]!.GetValue<long>() == seen, item.ToJsonString());
                }
                Check(Volatile.Read(ref at) - seen <= 10, "the work ran ahead");
                state = batch["state"]!.GetValue<string>();
            }
            while (state == "running");
            Check(seen == 2000 && state == "done", $"{state} after {seen}");
        });

        test("event streams: a stop and a close", () =>
        {
            var log = new BlockingCollection<string>();
            using var session = new Session(_ => stream =>
            {
                stream.Stopping.Register(() => log.Add("stopping"));
                stream.Stopping.Register(() => throw new InvalidOperationException("the work's own"));
                log.Add("waiting");
                log.Add(Refused(() => stream.Input()));
                stream.Write("bye");
            });
            string Next() => log.TryTake(out var s, Soon) ? s : "nothing";
            var id = session.Open();
            Check(Next() == "waiting", "the work did not start");
            session.Call("stop", new JsonObject { ["id"] = id });
            Check(new[] { Next(), Next() }.Order().SequenceEqual(new[] { "stopped", "stopping" }), "a stop");
            var batch = session.Read(id);
            Check(batch["items"]![0]!["value"]!.GetValue<string>() == "bye", "what it wrote while ending");
            Check(session.Read(id, 1)["state"]!.GetValue<string>() == "stopped", "stopped");
            id = session.Open();
            Check(Next() == "waiting", "the work did not start");
            session.Call("close", new JsonObject { ["id"] = id });
            Check(new[] { Next(), Next() }.Order().SequenceEqual(new[] { "closed", "stopping" }), "a close");
            // A close ends a read that waits.
            id = session.Open();
            var read = Task.Run(() => session.Call("read", new JsonObject { ["id"] = id, ["limit"] = 1, ["wait_ms"] = 1000 }));
            Thread.Sleep(50);
            Check(session.Streams.Close(Soon), "work is left");
            Check(read.Result.Error == "not_found", $"the read: {read.Result}");
            Check(session.Call("open", new JsonObject { ["parameters"] = null }).Error == "closed", "opened after the end");
        });

        test("event streams: what the host sees of a failure", () =>
        {
            foreach (var (code, error) in new (string, Exception)[] { ("failed", new Exception("password is hunter2")), ("exit_1", new RemoteError("exit_1", "it broke")) })
            {
                using var session = new Session(_ => _ => throw error);
                var batch = session.Read(session.Open());
                Check(batch["state"]!.GetValue<string>() == "failed" && batch["error"]!["code"]!.GetValue<string>() == code, batch.ToJsonString());
                Check(!batch.ToJsonString().Contains("hunter2"), "a private message");
            }
        });

        test("event streams: values", () =>
        {
            static JsonNode Deep(int levels)
            {
                JsonNode value = 0;
                for (var i = 0; i < levels; i++) value = new JsonArray(value);
                return value;
            }
            var refused = 0;
            using var session = new Session(_ => stream =>
            {
                foreach (var bad in new JsonNode[] { double.NaN, "\ud800", new string('x', 1 << 20), Deep(61) })
                {
                    try
                    {
                        stream.Write(bad);
                    }
                    catch (ArgumentException)
                    {
                        refused++;
                    }
                }
                var value = new JsonObject { ["text"] = "h\u00e9llo" };
                stream.Write(value);
                value["text"] = "changed";
                stream.Write(Deep(60));
                stream.Write(null);
            });
            var id = session.Open();
            var values = new List<string>();
            while (values.Count < 3)
            {
                values.AddRange(session.Read(id, values.Count)["items"]!.AsArray().Select(i => i!["value"]?.ToJsonString() ?? "null"));
            }
            Check(refused == 4, $"{refused} refused");
            Check(values[0] == "{\"text\":\"h\\u00E9llo\"}" && values[1] == Deep(60).ToJsonString() && values[2] == "null", string.Join(" ", values));
        });

        test("event streams: signals share the connection with calls", () =>
        {
            using var streams = new EventStreams(_ => stream =>
            {
                while (true) stream.Write(stream.Input());
            });
            var guest = new Guest(Descriptor, new Capability.Router().EventStreams(streams).Handle);
            using var host = new System.Net.Sockets.Socket(System.Net.Sockets.SocketType.Stream, System.Net.Sockets.ProtocolType.Tcp);
            using var listener = new System.Net.Sockets.TcpListener(System.Net.IPAddress.Loopback, 0);
            listener.Start();
            host.Connect(listener.LocalEndpoint);
            using var served = listener.AcceptTcpClient().GetStream();
            var serving = Task.Run(() => guest.Serve(served, served));
            using var wire = new System.Net.Sockets.NetworkStream(host);
            using var reader = new StreamReader(wire);
            void Send(string json) => wire.Write(Encoding.UTF8.GetBytes(json + "\n"));
            JsonNode Receive() => JsonNode.Parse(reader.ReadLine()!)!;
            JsonNode Call(string operation, string payload)
            {
                Send("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"1\",\"plugin\":{\"id\":\"p\",\"revision\":\"1\"},\"contract\":{\"name\":\"ext.stream\",\"version\":\"v2\"},\"operation\":\"" +
                    operation + "\",\"deadline\":\"2099-01-01T00:00:00Z\",\"payload\":" + payload + "}");
                while (true)
                {
                    var frame = Receive();
                    if (frame["frame"] is null) return frame["payload"] ?? throw new Exception(frame.ToJsonString());
                    signals.Add(frame);
                }
            }
            Send("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"hello\",\"operation\":\"session.hello\",\"deadline\":\"2099-01-01T00:00:00Z\"}");
            Receive();
            var id = Call("open", "{\"parameters\":null}")["id"]!.GetValue<string>();
            for (var n = 1; n <= 20; n++)
            {
                Call("read", $"{{\"id\":\"{id}\",\"after\":{n - 1},\"limit\":1}}");
                Call("send", $"{{\"id\":\"{id}\",\"input\":{n},\"value\":{n}}}");
                if (signals.Count == 0) signals.Add(Receive());
                Check(signals.Count == 1 && signals[0]["payload"]!["id"]!.GetValue<string>() == id, "one signal");
                Send($"{{\"frame\":\"reverse_response\",\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"{signals[0]["id"]}\",\"payload\":{{}}}}");
                signals.Clear();
                var batch = Call("read", $"{{\"id\":\"{id}\",\"after\":{n - 1},\"limit\":1}}");
                Check(batch["items"]![0]!["value"]!.GetValue<int>() == n, batch.ToJsonString());
                signals.Clear();
            }
            host.Shutdown(System.Net.Sockets.SocketShutdown.Send);
            Check(serving.Wait(Soon), "the guest did not end");
        });
    }

    static readonly List<JsonNode> signals = new();
}
