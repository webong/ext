package io.ext.peer;

import io.ext.guest.GuestException;
import io.ext.guest.NativeEngine;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Native live-peer lifecycle for desktop JNI on macOS and Linux. Android raises engine status
 * 4 (unsupported). Drain events on an application thread to answer directory, review and
 * invocation events using the app's directory and policy.
 * Byte arrays are complete UTF-8 JSON values and issued numeric tickets are unsigned 64-bit
 * values carried in a Java long.
 */
public final class LivePeer implements AutoCloseable {
    private static final int UNSUPPORTED = 4;
    private static final int CLOSED = 5;
    private static final int NOT_FOUND = 10;
    private static final byte[] EMPTY = "{}".getBytes(StandardCharsets.UTF_8);
    private final AtomicLong handle;

    /** A snapshot of the native peer, preserving JSON response values as bytes. */
    public record Status(String state, byte[] advertisement, String code, byte[] result) {}

    /** A native event. Only a nonzero ticket needs an answer. */
    public record Event(long sequence, long ticket, String kind, byte[] data) {}

    private LivePeer(StringBuilder configuration) throws GuestException {
        handle = new AtomicLong(NativeEngine.peerOpen(finish(configuration)));
    }

    /**
     * Opens a server for one app-owned contract. Publish it with {@link #startServer()}.
     * Answer each {@code peer_directory} event ({@code {operation, input}}) with the operation's result.
     */
    public static LivePeer server(byte[] descriptor, String namespace, String sessionId) throws GuestException {
        requireSupported();
        StringBuilder config = new StringBuilder("{\"object\":\"peer\",\"mode\":\"server\"");
        json(config, "descriptor", Objects.requireNonNull(descriptor, "descriptor"));
        string(config, "namespace", Objects.requireNonNull(namespace, "namespace"));
        if (sessionId != null) {
            string(config, "session_id", sessionId);
        }
        return new LivePeer(config);
    }

    /**
     * Opens a client pinned to one caller-selected advertisement and digest.
     * Answer each {@code peer_directory} event ({@code {operation, input}}) with the operation's result.
     */
    public static LivePeer client(byte[] advertisement, String bindingDigest) throws GuestException {
        requireSupported();
        StringBuilder config = new StringBuilder("{\"object\":\"peer\",\"mode\":\"client\"");
        json(config, "advertisement", Objects.requireNonNull(advertisement, "advertisement"));
        string(config, "binding_digest", Objects.requireNonNull(bindingDigest, "bindingDigest"));
        return new LivePeer(config);
    }

    /**
     * Opens a directory for listing or selecting active native peer advertisements.
     * Answer each {@code peer_directory} event ({@code {operation, input}}) with the operation's result.
     */
    public static LivePeer directory() throws GuestException {
        requireSupported();
        return new LivePeer(new StringBuilder("{\"object\":\"peer\",\"mode\":\"directory\""));
    }

    private static void requireSupported() throws GuestException {
        byte[] description = NativeEngine.peerCall(0, "describe", EMPTY);
        Map<String, Object> library = PeerJson.asObject(PeerJson.parse(description));
        Map<String, Object> objects = library == null ? null : PeerJson.asObject(library.get("objects"));
        if (objects == null || !objects.containsKey("peer")) {
            throw new GuestException(UNSUPPORTED);
        }
    }

    /** Starts publication. The ready state confirms the listener and initial lease. */
    public Status startServer() throws GuestException {
        return statusOf(call("start", EMPTY));
    }

    /** Starts the descriptor exchange for a selected advertisement. */
    public Status startDescriptor(int timeoutMilliseconds) throws GuestException {
        return exchange("descriptor", timeoutMilliseconds, null, null);
    }

    /** Starts an exchange carrying a complete ext.io.pc/v1 request envelope. */
    public Status startCall(byte[] request, int timeoutMilliseconds) throws GuestException {
        return exchange("call", timeoutMilliseconds, "request", Objects.requireNonNull(request, "request"));
    }

    /** Starts a directory lookup of all live registrations. */
    public Status startList(int timeoutMilliseconds) throws GuestException {
        return exchange("list", timeoutMilliseconds, null, null);
    }

    /** Starts a lookup by exact identity and contract, with optional session and operation. */
    public Status startSelect(byte[] selection, int timeoutMilliseconds) throws GuestException {
        return exchange("select", timeoutMilliseconds, "selection", Objects.requireNonNull(selection, "selection"));
    }

    public Status status() throws GuestException {
        return statusOf(call("status", EMPTY));
    }

    private Status exchange(String operation, int timeoutMilliseconds, String field, byte[] value) throws GuestException {
        StringBuilder input = PeerJson.quote(new StringBuilder("{\"operation\":"), operation);
        number(input, "timeout_ms", timeoutMilliseconds);
        if (field != null) {
            json(input, field, value);
        }
        return statusOf(call("start", finish(input)));
    }

    private static Status statusOf(byte[] response) {
        Map<String, Object> fields = PeerJson.asObject(PeerJson.parse(response));
        return new Status(PeerJson.asString(fields.get("state")), PeerJson.member(response, "advertisement"),
                          PeerJson.asString(fields.get("code")), PeerJson.member(response, "result"));
    }

    /** Returns native events, waiting at most the requested duration in the engine. */
    public List<Event> events(int timeoutMilliseconds, int max) throws GuestException {
        StringBuilder input = new StringBuilder("{\"timeout_ms\":").append(timeoutMilliseconds);
        number(input, "max", max);
        List<Event> events = new ArrayList<>();
        for (byte[] response : PeerJson.items(call("events", finish(input)))) {
            Map<String, Object> fields = PeerJson.asObject(PeerJson.parse(response));
            events.add(new Event(unsigned(fields.get("seq")), unsigned(fields.get("ticket")),
                                 PeerJson.asString(fields.get("kind")), PeerJson.member(response, "data")));
        }
        return List.copyOf(events);
    }

    /** Approves peer review or renewal with a null result, or denies it with a public error. */
    public void answerPolicy(long ticket, boolean allow) throws GuestException {
        if (allow) {
            answerResult(ticket, null);
        } else {
            answerError(ticket, "denied", "peer policy denied");
        }
    }

    public void answerResult(long ticket, byte[] result) throws GuestException {
        StringBuilder input = ticket(ticket);
        if (result == null) {
            input.append(",\"payload\":null");
        } else {
            json(input, "payload", result);
        }
        call("answer", finish(input));
    }

    public void answerError(long ticket, String code, String message) throws GuestException {
        StringBuilder input = ticket(ticket).append(",\"error\":{\"code\":");
        PeerJson.quote(input, Objects.requireNonNull(code, "code"));
        string(input, "message", Objects.requireNonNull(message, "message")).append('}');
        call("answer", finish(input));
    }

    /** Begins graceful shutdown. Continue draining events until the peer is closed. */
    public Status stop() throws GuestException {
        return statusOf(call("stop", EMPTY));
    }

    /** Releases the native peer. Stop and drain first for graceful withdrawal. */
    @Override
    public void close() throws GuestException {
        long owned = handle.getAndSet(0);
        if (owned != 0) {
            NativeEngine.peerClose(owned);
        }
    }

    private byte[] call(String operation, byte[] input) throws GuestException {
        long owned = handle.get();
        if (owned == 0) {
            throw new GuestException(CLOSED);
        }
        try {
            // The engine retains in-flight objects and rejects a stale closed ID.
            return NativeEngine.peerCall(owned, operation, input);
        } catch (GuestException error) {
            if (error.status() == NOT_FOUND && handle.get() == 0) {
                throw new GuestException(CLOSED);
            }
            throw error;
        }
    }

    private static long unsigned(Object number) {
        return Long.parseUnsignedLong(((PeerJson.Raw) number).text());
    }

    private static StringBuilder ticket(long ticket) {
        return new StringBuilder("{\"ticket\":").append(Long.toUnsignedString(ticket));
    }

    private static StringBuilder key(StringBuilder out, String key) {
        return out.append(",\"").append(key).append("\":");
    }

    private static StringBuilder string(StringBuilder out, String key, String value) {
        return PeerJson.quote(key(out, key), value);
    }

    private static void number(StringBuilder out, String key, int value) {
        key(out, key).append(value);
    }

    private static void json(StringBuilder out, String key, byte[] value) throws GuestException {
        int status = NativeEngine.validateJson(value);
        if (status != 0) {
            throw new GuestException(status);
        }
        key(out, key).append(new String(value, StandardCharsets.UTF_8));
    }

    private static byte[] finish(StringBuilder out) {
        return out.append('}').toString().getBytes(StandardCharsets.UTF_8);
    }
}
