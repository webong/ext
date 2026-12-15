using System.Text.Json.Nodes;
using EXT.IO.Host;

internal static class PeerDriver
{
    public static int Run()
    {
        var engine = new Engine();
        var peers = new Dictionary<string, LivePeer>();
        try
        {
            string? line;
            while ((line = Console.ReadLine()) is not null)
            {
                JsonObject reply;
                try
                {
                    var command = JsonNode.Parse(line)!.AsObject();
                    var name = Text(command, "name")!;
                    var method = Text(command, "method");
                    var input = command["input"]?.AsObject() ?? new JsonObject();
                    var result = method switch
                    {
                        "open" => Open(engine, peers, name, input),
                        "close" => Close(peers, name),
                        _ => peers.TryGetValue(name, out var peer)
                            ? Call(peer, method, input)
                            : throw new HostException(10, "find peer"),
                    };
                    reply = new JsonObject { ["status"] = "ok", ["result"] = result };
                }
                catch (HostException error)
                {
                    reply = new JsonObject { ["status"] = error.Status, ["diagnostic"] = error.Message };
                }
                catch (Exception error)
                {
                    reply = new JsonObject { ["status"] = "invalid", ["diagnostic"] = error.Message };
                }
                Console.WriteLine(reply.ToJsonString());
            }
            return 0;
        }
        finally
        {
            foreach (var peer in peers.Values)
            {
                peer.Dispose();
            }
        }
    }

    private static JsonNode? Open(Engine engine, Dictionary<string, LivePeer> peers, string name, JsonObject input)
    {
        if (peers.ContainsKey(name))
        {
            throw new HostException(18, "open peer");
        }
        var path = Text(input, "ledger_path");
        var library = Text(input, "ledger_library");
        var peer = Text(input, "mode") switch
        {
            "server" => engine.LivePeerServer(input["descriptor"]!, Text(input, "namespace")!,
                Text(input, "session_id"), path, library),
            "client" => engine.LivePeerClient(input["advertisement"]!, Text(input, "binding_digest")!, path, library),
            "directory" => engine.LivePeerDirectory(path, library),
            _ => throw new HostException(1, "open peer"),
        };
        peers.Add(name, peer);
        return null;
    }

    private static JsonNode? Close(Dictionary<string, LivePeer> peers, string name)
    {
        if (peers.Remove(name, out var peer))
        {
            peer.Dispose();
        }
        return null;
    }

    private static JsonNode? Call(LivePeer peer, string? method, JsonObject input)
    {
        switch (method)
        {
            case "start":
                var timeout = input["timeout_ms"]?.GetValue<uint>() ?? 7_000;
                return Status(Text(input, "operation") switch
                {
                    "descriptor" => peer.StartDescriptor(timeout),
                    "call" => peer.StartCall(input["request"]!, timeout),
                    "list" => peer.StartList(timeout),
                    "select" => peer.StartSelect(input["selection"]!.AsObject(), timeout),
                    null => peer.StartServer(),
                    _ => throw new HostException(1, "peer start"),
                });

            case "status": return Status(peer.Status());

            case "events":
                var events = new JsonArray();
                foreach (var item in peer.Events(input["timeout_ms"]?.GetValue<uint>() ?? 0, input["max"]?.GetValue<uint>() ?? 16))
                {
                    events.Add(new JsonObject
                    {
                        ["seq"] = item.Sequence, ["ticket"] = item.Ticket, ["kind"] = item.Kind, ["data"] = item.Data,
                    });
                }
                return events;

            case "answer":
                var ticket = input["ticket"]!.GetValue<ulong>();
                if (input["allow"]?.GetValue<bool>() is bool allow) peer.AnswerPolicy(ticket, allow);
                else if (input["error"] is JsonObject error) peer.AnswerError(ticket, Text(error, "code")!, Text(error, "message")!);
                else if (input.ContainsKey("payload")) peer.AnswerResult(ticket, input["payload"]);
                else throw new HostException(1, "peer answer");
                return null;

            case "stop": return Status(peer.Stop());
            default: throw new HostException(4, "peer driver method");
        }
    }

    private static JsonObject Status(PeerStatus status)
    {
        var state = new JsonObject { ["state"] = status.State };
        if (status.Advertisement is not null) state["advertisement"] = status.Advertisement;
        if (status.Code is not null) state["code"] = status.Code;
        if (status.Result is not null) state["result"] = status.Result;
        return state;
    }

    private static string? Text(JsonObject value, string key) => value[key]?.GetValue<string>();
}
