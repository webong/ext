package io.github.webong.ext.plugin;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Map;

/** JSON-line bridge for the cross-language native peer checks. */
public final class PeerDriver {
    private static final String[] CODES = {
        "ok", "invalid", "denied", "mismatch", "unsupported", "closed", "timeout", "io",
        "out_of_memory", "draining", "not_found", "ambiguous", "canceled", "updating",
        "capacity", "sequence", "protocol", "expired", "exists", "missing",
    };

    private PeerDriver() {}

    public static void main(String[] args) throws Exception {
        Map<String, LivePeer> peers = new HashMap<>();
        try {
            BufferedReader reader = new BufferedReader(new InputStreamReader(System.in, StandardCharsets.UTF_8));
            String line;
            while ((line = reader.readLine()) != null) {
                try {
                    byte[] frame = line.getBytes(StandardCharsets.UTF_8);
                    Map<String, Object> command = Json.object(Json.parse(frame));
                    String name = text(command, "name");
                    byte[] input = Json.member(frame, "input");
                    System.out.println("{\"status\":\"ok\",\"result\":" + run(peers, name, text(command, "method"), input) + "}");
                } catch (GuestException error) {
                    int status = error.status();
                    failure(status >= 0 && status < CODES.length ? CODES[status] : "unknown", error.getMessage());
                } catch (RuntimeException error) {
                    failure("invalid", error.toString());
                }
            }
        } finally {
            for (LivePeer peer : peers.values()) {
                peer.close();
            }
        }
    }

    private static String run(Map<String, LivePeer> peers, String name, String method, byte[] input) throws GuestException {
        if (method.equals("open")) {
            if (peers.containsKey(name)) throw new GuestException(18);
            var values = Json.object(Json.parse(input));
            String path = text(values, "ledger_path");
            String library = text(values, "ledger_library");
            LivePeer peer = switch (text(values, "mode")) {
                case "server" -> LivePeer.server(Json.member(input, "descriptor"), text(values, "namespace"),
                                                  text(values, "session_id"), path, library);
                case "client" -> LivePeer.client(Json.member(input, "advertisement"), text(values, "binding_digest"), path, library);
                case "directory" -> LivePeer.directory(path, library);
                default -> throw new GuestException(1);
            };
            peers.put(name, peer);
            return "null";
        }
        LivePeer peer = peers.get(name);
        if (peer == null) {
            if (method.equals("close")) return "null";
            throw new GuestException(10);
        }
        return switch (method) {
            case "start" -> {
                var values = Json.object(Json.parse(input));
                String operation = text(values, "operation");
                int timeout = integer(values, "timeout_ms", 7000);
                yield status(switch (operation == null ? "" : operation) {
                    case "" -> peer.startServer();
                    case "descriptor" -> peer.startDescriptor(timeout);
                    case "call" -> peer.startCall(Json.member(input, "request"), timeout);
                    case "list" -> peer.startList(timeout);
                    case "select" -> peer.startSelect(Json.member(input, "selection"), timeout);
                    default -> throw new GuestException(1);
                });
            }
            case "status" -> status(peer.status());
            case "events" -> {
                var values = Json.object(Json.parse(input));
                StringBuilder out = new StringBuilder("[");
                for (LivePeer.Event event : peer.events(integer(values, "timeout_ms", 0), integer(values, "max", 16))) {
                    if (out.length() > 1) out.append(',');
                    out.append("{\"seq\":").append(Long.toUnsignedString(event.sequence()))
                        .append(",\"ticket\":").append(Long.toUnsignedString(event.ticket())).append(",\"kind\":");
                    Json.quote(out, event.kind());
                    json(out, "data", event.data());
                    out.append('}');
                }
                yield out.append(']').toString();
            }
            case "answer" -> {
                var values = Json.object(Json.parse(input));
                long ticket = Long.parseUnsignedLong(((Json.Num)values.get("ticket")).text());
                var error = Json.object(values.get("error"));
                if (values.get("allow") instanceof Boolean allow) peer.answerPolicy(ticket, allow);
                else if (error != null) {
                    peer.answerError(ticket, text(error, "code"), text(error, "message"));
                } else if (values.containsKey("payload")) peer.answerResult(ticket, Json.member(input, "payload"));
                else throw new GuestException(1);
                yield "null";
            }
            case "stop" -> status(peer.stop());
            case "close" -> { peers.remove(name); peer.close(); yield "null"; }
            default -> throw new GuestException(4);
        };
    }

    private static String status(LivePeer.Status status) {
        StringBuilder out = Json.quote(new StringBuilder("{\"state\":"), status.state());
        if (status.advertisement() != null) json(out, "advertisement", status.advertisement());
        if (status.code() != null) Json.quote(out.append(",\"code\":"), status.code());
        if (status.result() != null) json(out, "result", status.result());
        return out.append('}').toString();
    }

    private static void failure(String status, String diagnostic) {
        StringBuilder out = new StringBuilder("{\"status\":");
        Json.quote(out, status);
        Json.quote(out.append(",\"diagnostic\":"), diagnostic);
        System.out.println(out.append('}'));
    }

    private static void json(StringBuilder out, String key, byte[] value) {
        Json.quote(out.append(','), key).append(':').append(value == null ? "null" : new String(value, StandardCharsets.UTF_8));
    }

    private static String text(Map<String, Object> values, String key) {
        return Json.string(values.get(key));
    }

    private static int integer(Map<String, Object> values, String key, int defaultValue) {
        return values.get(key) instanceof Json.Num number ? Integer.parseInt(number.text()) : defaultValue;
    }
}
