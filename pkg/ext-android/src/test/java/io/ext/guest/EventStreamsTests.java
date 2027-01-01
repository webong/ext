package io.ext.guest;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;

/**
 * The shared cases every implementation of ext.stream/v2 runs (lib/pledge/testdata/v1/stream-cases.json),
 * then what they leave to the binding, over a served connection. Run from GuestTests.
 */
@SuppressWarnings("try") // closing a host waits for its guest
final class EventStreamsTests {
    private EventStreamsTests() {}

    private static final byte[] END = new byte[0];

    /** Frames one thread writes and another reads. */
    private static final class Pipe extends InputStream {
        final LinkedBlockingQueue<byte[]> lines = new LinkedBlockingQueue<>();
        private byte[] current = END;
        private int at;

        @Override
        public int read() throws IOException {
            if (at == current.length) {
                try {
                    current = lines.take();
                } catch (InterruptedException e) {
                    throw new IOException(e);
                }
                at = 0;
                if (current == END) {
                    return -1;
                }
            }
            return current[at++] & 0xff;
        }

        OutputStream output() {
            return new OutputStream() {
                private final ByteArrayOutputStream line = new ByteArrayOutputStream();

                @Override
                public void write(int b) {
                    line.write(b);
                }

                @Override
                public void flush() {
                    lines.add(line.toByteArray());
                    line.reset();
                }
            };
        }
    }

    private static final class Refused extends Exception {
        private static final long serialVersionUID = 1L;

        Refused(String code) {
            super(code);
        }
    }

    private record Batch(List<Object> values, String state, Map<String, Object> error) {}

    /** The host's end of one served connection. */
    private static final class Host implements AutoCloseable {
        final EventStreams streams;
        volatile String scope = "host";
        int signals;
        private final Guest guest;
        private final Pipe toGuest = new Pipe();
        private final Pipe fromGuest = new Pipe();
        private final Thread serving;
        private final AtomicReference<Exception> failure = new AtomicReference<>();

        Host(EventStreams.Options options, EventStreams.Opener opener) throws Exception {
            streams = new EventStreams(options.scope(call -> scope), opener);
            guest = new Guest(new Descriptor(new Identity("java/streams", "r1"), List.of(EventStreams.CONTRACT),
                    List.of(EventStreams.SIGNAL)), call -> {
                        require(streams.serves(call), "another contract");
                        return streams.handle(call);
                    });
            serving = new Thread(() -> {
                try {
                    JsonLine.serve(guest, toGuest, fromGuest.output());
                } catch (Exception e) {
                    failure.set(e);
                }
            });
            serving.start();
            send(GuestTests.HELLO);
            Object reverse = Json.object(receive().get("payload")).get("reverse");
            same(parse("[{\"name\":\"ext.stream.signal\",\"version\":\"v2\",\"operations\":[{\"name\":\"ready\"}]}]"), reverse, "reverse");
        }

        void send(String frame) {
            toGuest.lines.add((frame + "\n").getBytes(StandardCharsets.UTF_8));
        }

        Map<String, Object> receive() throws Exception {
            byte[] line = fromGuest.lines.poll(10, TimeUnit.SECONDS);
            require(line != null, "the guest wrote nothing");
            return Json.object(Json.parse(line));
        }

        Object call(String operation, String payload) throws Exception {
            send("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"1\",\"plugin\":{\"id\":\"java/streams\",\"revision\":\"r1\"},"
                    + "\"contract\":{\"name\":\"ext.stream\",\"version\":\"v2\"},\"operation\":\"" + operation + "\",\"payload\":"
                    + payload + ",\"deadline\":\"2099-01-01T00:00:00Z\"}");
            while (true) {
                Map<String, Object> frame = receive();
                if (frame.containsKey("frame")) {
                    require("ready".equals(frame.get("operation")) && !frame.containsKey("parent"), "signal " + frame);
                    signals++;
                    send("{\"frame\":\"reverse_response\",\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"" + frame.get("id") + "\",\"payload\":{}}");
                } else if (frame.containsKey("error")) {
                    throw new Refused(Json.string(Json.object(frame.get("error")).get("code")));
                } else {
                    return frame.get("payload");
                }
            }
        }

        String open(String parameters) throws Exception {
            return Json.string(Json.object(call("open", "{\"parameters\":" + parameters + "}")).get("id"));
        }

        void on(String id, String operation, String more) throws Exception {
            call(operation, "{\"id\":\"" + id + "\"" + more + "}");
        }

        Map<String, Object> read(String id, int after) throws Exception {
            return Json.object(call("read", "{\"id\":\"" + id + "\",\"after\":" + after + ",\"ack\":" + after
                    + ",\"limit\":256,\"wait_ms\":1000}"));
        }

        /** Reads until something is new or the stream has ended. */
        Batch next(String id, int after) throws Exception {
            while (true) {
                Map<String, Object> batch = read(id, after);
                List<Object> values = new ArrayList<>();
                for (Object item : (List<?>) batch.get("items")) {
                    values.add(Json.object(item).get("value"));
                }
                String state = Json.string(batch.get("state"));
                if (!values.isEmpty() || !"running".equals(state)) {
                    return new Batch(values, state, Json.object(batch.get("error")));
                }
            }
        }

        /** The signals since the last look: a call's answer comes after every frame written before it. */
        int ready() throws Exception {
            on("no-such-stream", "close", "");
            int count = signals;
            signals = 0;
            return count;
        }

        void hangUp() throws Exception {
            toGuest.lines.add(END);
            serving.join(10_000);
            require(!serving.isAlive(), "the guest did not end");
            if (failure.get() != null) {
                throw failure.get();
            }
        }

        @Override
        public void close() throws Exception {
            if (serving.isAlive()) {
                hangUp();
            }
            require(streams.close(Duration.ofSeconds(10)), "work still runs");
            require(streams.close(Duration.ZERO), "closing twice");
            guest.close();
        }
    }

    /** Work a test drives: its stream, and how it ends. */
    private static final class Driven {
        final EventStream stream;
        final CountDownLatch end = new CountDownLatch(1);
        volatile RemoteError error;

        Driven(EventStream stream) {
            this.stream = stream;
        }

        void run() throws Exception {
            end.await();
            if (error != null) {
                throw error;
            }
        }

        void finish() throws Exception {
            end.countDown();
            while (!stream.isFinished()) {
                Thread.sleep(1);
            }
        }
    }

    private static void require(boolean ok, String what) {
        if (!ok) {
            throw new AssertionError(what);
        }
    }

    private static void same(Object expected, Object got, String at) {
        require(Objects.equals(expected, got), at + ": expected " + expected + ", got " + got);
    }

    private static Object parse(String json) {
        return Json.parse(json.getBytes(StandardCharsets.UTF_8));
    }

    private static byte[] bytes(String text) {
        return text.getBytes(StandardCharsets.UTF_8);
    }

    private static String text(Object value) {
        if (value == null || value == Json.NULL) {
            return "null";
        }
        if (value instanceof String s) {
            return Json.quote(new StringBuilder(), s).toString();
        }
        if (value instanceof Json.Num n) {
            return n.text();
        }
        List<String> parts = new ArrayList<>();
        if (value instanceof List<?> list) {
            for (Object item : list) {
                parts.add(text(item));
            }
            return "[" + String.join(",", parts) + "]";
        }
        Map<String, Object> members = Json.object(value);
        if (members == null) {
            return value.toString();
        }
        for (Map.Entry<String, Object> member : members.entrySet()) {
            parts.add(text(member.getKey()) + ":" + text(member.getValue()));
        }
        return "{" + String.join(",", parts) + "}";
    }

    private interface Step {
        void run() throws Exception;
    }

    private static void refused(String code, Step step, String at) throws Exception {
        try {
            step.run();
        } catch (Refused e) {
            same(code, e.getMessage(), at);
            return;
        }
        throw new AssertionError(at + ": accepted");
    }

    private static EventStreamException.Code fails(Step step) throws Exception {
        try {
            step.run();
            return null;
        } catch (EventStreamException e) {
            return e.code();
        }
    }

    static void cases() throws Exception {
        String directory = System.getenv("EXT_FIXTURES");
        Path file = Path.of(directory == null || directory.isEmpty() ? "lib/pledge/testdata/v1" : directory, "stream-cases.json");
        List<?> cases = (List<?>) Json.object(Json.parse(Files.readAllBytes(file))).get("cases");
        require(cases.size() >= 28, "only " + cases.size() + " cases");
        for (Object entry : cases) {
            run(Json.object(entry));
        }
    }

    private static int bound(Map<String, Object> options, String name, int absent) {
        return options.get(name) instanceof Json.Num n ? Integer.parseInt(n.text()) : absent;
    }

    private static void run(Map<String, Object> entry) throws Exception {
        Map<String, Object> given = entry.get("options") == null ? Map.of() : Json.object(entry.get("options"));
        EventStreams.Options options = new EventStreams.Options().capacity(bound(given, "capacity", 8))
                .maxItems(bound(given, "max_items", 1024)).maxInputs(bound(given, "max_inputs", 64))
                .maxBytes(bound(given, "max_bytes", 4 << 20));
        if (given.get("lifetime") instanceof String lifetime) {
            options.lifetime(EventStreams.Lifetime.valueOf(lifetime.toUpperCase(java.util.Locale.ROOT)));
        }
        LinkedBlockingQueue<Driven> started = new LinkedBlockingQueue<>();
        Map<String, Driven> named = new HashMap<>();
        Map<String, Object> ids = new HashMap<>();
        try (Host host = new Host(options, (call, parameters) -> stream -> {
            Driven driven = new Driven(stream);
            started.add(driven);
            driven.run();
        })) {
            try {
                int index = 0;
                for (Object item : (List<?>) entry.get("steps")) {
                    Map<String, Object> step = Json.object(item);
                    String at = entry.get("name") + ", step " + index++;
                    Driven driven = named.get(step.get("stream") instanceof String s ? s : "");
                    if (step.get("call") instanceof String operation) {
                        Object payload = step.get("payload");
                        Map<String, Object> members = Json.object(payload);
                        if (members != null && ids.containsKey(members.get("id"))) {
                            members.put("id", ids.get(members.get("id")));
                        }
                        host.scope = step.get("scope") instanceof String s ? s : "host";
                        if (step.get("error") instanceof String code) {
                            refused(code, () -> host.call(operation, text(payload)), at);
                        } else {
                            Object answer = host.call(operation, text(payload));
                            if (operation.equals("open")) {
                                String name = Json.string(step.get("as"));
                                ids.put("$" + (name == null ? "id" : name), Json.object(answer).remove("id"));
                                named.put(name == null ? "" : name, started.take());
                            }
                            same(step.get("response"), answer, at);
                        }
                        host.scope = "host";
                    } else if (step.containsKey("write")) {
                        EventStreamException.Code expected = Boolean.TRUE.equals(step.get("full")) ? EventStreamException.Code.FULL
                                : Boolean.TRUE.equals(step.get("closed")) ? EventStreamException.Code.CLOSED : null;
                        same(expected, fails(() -> driven.stream.write(bytes(text(step.get("write"))), Duration.ZERO)), at);
                    } else if (step.containsKey("finish")) {
                        Map<String, Object> error = Json.object(step.get("finish"));
                        if (error != null) {
                            driven.error = new RemoteError(Json.string(error.get("code")), Json.string(error.get("message")));
                        }
                        driven.finish();
                    } else if (step.containsKey("input")) {
                        same(step.get("input"), Json.parse(driven.stream.input(Duration.ZERO)), at);
                    } else if (step.containsKey("input_empty")) {
                        same(EventStreamException.Code.EMPTY, fails(() -> driven.stream.input(Duration.ZERO)), at);
                    } else if (step.containsKey("stopping")) {
                        same(step.get("stopping"), driven.stream.isStopping(), at);
                    } else if (step.get("ready") instanceof Json.Num count) {
                        same(Integer.parseInt(count.text()), host.ready(), at);
                    } else {
                        throw new AssertionError("an unknown step: " + at);
                    }
                }
            } finally {
                for (Driven driven : named.values()) {
                    driven.end.countDown();
                }
            }
        }
    }

    static void writerWaits() throws Exception {
        AtomicInteger written = new AtomicInteger();
        try (Host host = new Host(new EventStreams.Options().maxItems(10), (call, parameters) -> {
            if (!(Json.parse(parameters) instanceof Json.Num count)) {
                throw new RemoteError("no_count", "a count is needed");
            }
            return stream -> {
                for (int n = 1; n <= Integer.parseInt(count.text()); n++) {
                    stream.write(bytes(String.valueOf(n)));
                    written.set(n);
                }
            };
        })) {
            refused("no_count", () -> host.open("null"), "open");
            String id = host.open("2000");
            int seen = 0;
            while (true) {
                Batch batch = host.next(id, seen);
                for (Object value : batch.values()) {
                    same(new Json.Num(String.valueOf(++seen)), value, "item");
                }
                require(written.get() <= seen + 10, "the work ran ahead");
                if (!"running".equals(batch.state())) {
                    same("done", batch.state(), "state");
                    break;
                }
            }
            same(2000, seen, "items");
        }
    }

    static void stopAndClose() throws Exception {
        List<String> log = Collections.synchronizedList(new ArrayList<>());
        LinkedBlockingQueue<String> ended = new LinkedBlockingQueue<>();
        try (Host host = new Host(new EventStreams.Options(), (call, parameters) -> stream -> {
            stream.onStop(() -> {
                throw new IllegalStateException("a hook of its own");
            });
            CountDownLatch asked = new CountDownLatch(1);
            stream.onStop(() -> {
                log.add("asked");
                asked.countDown();
            });
            try {
                while (true) {
                    stream.write(stream.input());
                }
            } catch (EventStreamException e) {
                if (e.code() == EventStreamException.Code.STOPPED) {
                    stream.write(bytes("\"bye\""));
                }
                // A hook is dropped when the work returns first, so the work waits for its own.
                ended.add(asked.await(10, TimeUnit.SECONDS) ? e.code().name() : "no hook");
                throw e;
            }
        })) {
            String id = host.open("null");
            host.on(id, "send", ",\"input\":1,\"value\":\"x\"");
            same(List.of("x"), host.next(id, 0).values(), "echo");
            host.on(id, "stop", "");
            same(List.of("bye"), host.next(id, 1).values(), "last");
            same("stopped", host.next(id, 2).state(), "state");
            same("STOPPED", ended.poll(20, TimeUnit.SECONDS), "why");
            same(List.of("asked"), log, "hooks");

            String other = host.open("null");
            host.on(other, "send", ",\"input\":1,\"value\":1");
            host.next(other, 0); // the work has set its hooks
            host.on(other, "close", "");
            refused("not_found", () -> host.read(other, 0), "read");
            same("CLOSED", ended.poll(20, TimeUnit.SECONDS), "why");
            same(List.of("asked", "asked"), log, "hooks");
        }
    }

    static void failures() throws Exception {
        try (Host host = new Host(new EventStreams.Options(), (call, how) -> stream -> {
            switch (Json.string(Json.parse(how))) {
                case "said" -> throw new RemoteError("exit_1", "it \"ended\"");
                case "code" -> throw new RemoteError(null, "x");
                case "long" -> throw new RemoteError("c".repeat(200), "x");
                case "cut" -> throw new RemoteError("cut", "a\0b");
                case "error" -> throw new AssertionError("/a/secret/path");
                default -> throw new IOException("/a/secret/path");
            }
        })) {
            for (String how : List.of("said", "code", "long", "cut", "error", "private")) {
                Batch end = host.next(host.open("\"" + how + "\""), 0);
                same("failed", end.state(), how);
                same(how.equals("said") ? Map.of("code", "exit_1", "message", "it \"ended\"")
                        : Map.of("code", "failed", "message", "the stream's work failed"), end.error(), how);
            }
        }
    }

    static void values() throws Exception {
        List<String> wrong = Collections.synchronizedList(new ArrayList<>());
        String deep = "[".repeat(60) + "1" + "]".repeat(60);
        try (Host host = new Host(new EventStreams.Options(), (call, parameters) -> stream -> {
            for (byte[] bad : List.of(bytes("[" + deep + "]"), bytes(""), bytes("{"), bytes("1 2"), new byte[] {'"', (byte) 0xff, '"'})) {
                if (fails(() -> stream.write(bad)) != EventStreamException.Code.INVALID) {
                    wrong.add(new String(bad, StandardCharsets.UTF_8));
                }
            }
            stream.write(bytes(deep));
            stream.write(bytes("{\"é😀\":12345678901234567890.5}"));
        })) {
            String id = host.open("null");
            List<Object> values = new ArrayList<>();
            while (values.size() < 2) {
                values.addAll(host.next(id, values.size()).values());
            }
            same(List.of(), wrong, "accepted");
            same(List.of(parse(deep), parse("{\"é😀\":12345678901234567890.5}")), values, "values");
        }
    }

    /** Other threads that wait in the stream, or keep it, when its work returns. */
    static void outlives() throws Exception {
        AtomicReference<EventStream> kept = new AtomicReference<>();
        LinkedBlockingQueue<String> waited = new LinkedBlockingQueue<>();
        try (Host host = new Host(new EventStreams.Options(), (call, parameters) -> stream -> {
            kept.set(stream);
            CountDownLatch waiting = new CountDownLatch(1);
            new Thread(() -> {
                waiting.countDown();
                try {
                    waited.add(String.valueOf(fails(stream::input)));
                } catch (Exception e) {
                    waited.add(e.toString());
                }
            }).start();
            waiting.await();
            Thread.sleep(20);
        })) {
            String id = host.open("null");
            same("done", host.next(id, 0).state(), "state");
            same("CLOSED", waited.poll(5, TimeUnit.SECONDS), "the waiting thread");
            host.on(id, "close", "");
            EventStream stream = kept.get();
            same(EventStreamException.Code.CLOSED, fails(() -> stream.write(bytes("1"))), "write");
            require(!stream.isStopping(), "stopping");
            stream.onStop(() -> waited.add("hook"));
            require(waited.isEmpty(), "the work has returned");
        }
    }

    static void connectionEnds() throws Exception {
        LinkedBlockingQueue<Driven> started = new LinkedBlockingQueue<>();
        try (Host host = new Host(new EventStreams.Options(), (call, parameters) -> stream -> {
            Driven driven = new Driven(stream);
            started.add(driven);
            driven.run();
        })) {
            host.open("null");
            Driven driven = started.take();
            host.hangUp();
            int written = host.fromGuest.lines.size();
            driven.stream.write(bytes("1")); // its signal has nowhere to go
            same(written, host.fromGuest.lines.size(), "frames after the session");
            require(!host.streams.close(Duration.ofMillis(10)), "the work still runs");
            require(driven.stream.isStopping(), "stopping");
            same(EventStreamException.Code.CLOSED, fails(() -> driven.stream.write(bytes("2"))), "write");
            driven.finish();
        }
    }

    static void interrupts() throws Exception {
        LinkedBlockingQueue<Thread> threads = new LinkedBlockingQueue<>();
        try (Host host = new Host(new EventStreams.Options(), (call, parameters) -> stream -> {
            threads.add(Thread.currentThread());
            stream.input();
        })) {
            String id = host.open("null");
            threads.take().interrupt();
            same("failed", host.next(id, 0).state(), "state");
        }
    }

    static void bounds() throws Exception {
        for (EventStreams.Options options : List.of(new EventStreams.Options().capacity(0), new EventStreams.Options().capacity(1025),
                new EventStreams.Options().maxItems(0), new EventStreams.Options().maxInputs(-1), new EventStreams.Options().maxBytes(1 << 19))) {
            try (EventStreams streams = new EventStreams(options, (call, parameters) -> stream -> {})) {
                throw new AssertionError("accepted");
            } catch (GuestException e) {
                same(1, e.status(), "status");
            }
        }
    }
}
