package io.ext.guest;






import io.ext.store.PackageWriter;
import io.ext.store.PackageStore;
import io.ext.store.DownloadTests;
import io.ext.store.ArchiveTests;
import io.ext.store.StoreTests;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;

/** A plain runner (no test framework is assumed): run with `java -ea`. */
public final class GuestTests {
    private static int failures;

    public static void main(String[] args) throws Exception {
        if (args.length == 2 && args[0].equals("--writer-probe")) {
            int result = StoreTests.status(() -> new PackageWriter(args[1]).close());
            if (result != PackageStore.EXISTS) throw new AssertionError("writer contention: " + result);
            return;
        }
        run("package writer: scope, contention and ownership", StoreTests::writer);

        run("descriptor is served by the engine", GuestTests::descriptor);
        run("echo keeps number text", GuestTests::echoKeepsNumbers);
        run("absent payload becomes null", GuestTests::absentPayload);
        run("public error keeps code and retry hint", GuestTests::publicError);
        run("private error is sanitized", GuestTests::privateError);
        run("operation outside the descriptor is rejected", GuestTests::outsideDescriptor);
        run("malformed request is a transport failure", GuestTests::malformed);
        run("expired deadline does not run the handler", GuestTests::expired);
        run("cooperative wait stops at the deadline", GuestTests::waitStops);
        run("concurrent invocations", GuestTests::concurrent);
        run("closed guest rejects calls and close is idempotent", GuestTests::closed);
        run("json line serves hello then requests", GuestTests::jsonLine);
        run("json line rejects malformed and bad hello frames", GuestTests::jsonLineRejects);
        run("frames are judged as the Go contract judges them", FramesTests::frames);
        run("the rate limiter reproduces every step", FramesTests::limiter);
        run("the wire model is judged as the Go contract judges it", FramesTests::model);
        run("router: the descriptor declares progress and reverse", RouterTests::descriptor);
        run("router: events come in order before the response", RouterTests::eventsInOrder);
        run("router: a flood is limited, counted and closed with a marker", RouterTests::flood);
        run("router: an operation that did not declare progress cannot report", RouterTests::undeclared);
        run("router: an event that breaks the rules is refused and never sent", RouterTests::invalidEvents);
        run("router: a reverse call names the call and returns the answer", RouterTests::reverseCall);
        run("router: reverse calls of one handler run at once", RouterTests::reverseAtOnce);
        run("router: a session-scoped request carries no parent", RouterTests::sessionScoped);
        run("router: a call-scoped caller ends with its call", RouterTests::callScopeEnds);
        run("router: an answer to an abandoned request is dropped", RouterTests::abandoned);
        run("router: what the host may not do ends the session", RouterTests::violations);
        run("router: a connection that ends releases a waiting handler", RouterTests::connectionEnds);
        run("router: a request may follow the hello right away", RouterTests::pipelinedAfterHello);
        run("event streams: the shared cases", EventStreamsTests::cases);
        run("event streams: a writer waits for the host", EventStreamsTests::writerWaits);
        run("event streams: input, a stop and a close", EventStreamsTests::stopAndClose);
        run("event streams: what the host sees of a failure", EventStreamsTests::failures);
        run("event streams: values", EventStreamsTests::values);
        run("event streams: a stream outlives its work safely", EventStreamsTests::outlives);
        run("event streams: they go on when the connection has ended", EventStreamsTests::connectionEnds);
        run("event streams: a waiting thread can be interrupted", EventStreamsTests::interrupts);
        run("event streams: bounds out of range are refused", EventStreamsTests::bounds);
        run("router: a guest invoked directly has no frames", RouterTests::withoutFrames);
        run("router: the hello may leave out the plugin, contract and surface", RouterTests::bareHello);
        run("data endpoints reproduce the shared fixture", EndpointTests::fixture);
        run("data endpoint inputs and statuses", EndpointTests::inputs);
        run("package store: statuses are the engine's", StoreTests::statuses);
        run("package store: an empty or missing root has nothing to find", StoreTests::emptyAndMissing);
        run("package store: install, upgrade, replace and remove", StoreTests::lifecycle);
        run("package store: a source that is not what its manifest says is not installed", StoreTests::defects);
        run("package store: directories that are not what their name says", StoreTests::names);
        run("package store: limits bound an artifact and a tree", StoreTests::limits);
        run("package store: preserveExecutable keeps the execute bit of a file artifact", StoreTests::preserveExecutable);
        run("package store: paths reach the engine as UTF-8", StoreTests::utf8Paths);
        run("package store: shared between threads, and close waits for calls", StoreTests::threads);
        run("package store: reports cover every entry", StoreTests::reports);
        run("package store: an entrypoint is resolved for a reviewed package on a platform", StoreTests::discovery);
        run("layered store: the highest root serves, a damaged winner fails closed", StoreTests::layered);
        run("layered store: refuses what is not a set of roots", StoreTests::layeredRefusals);
        run("archive install: every case of the shared fixtures", ArchiveTests::cases);
        run("archive install: arguments, a missing archive and a closed store", ArchiveTests::arguments);
        run("archive download: every case of the shared fixtures over local TLS", DownloadTests::cases);
        System.out.println(failures == 0 ? "all Java plugin tests passed" : failures + " Java plugin tests FAILED");
        System.exit(failures == 0 ? 0 : 1);
    }

    interface Check {
        void run() throws Exception;
    }

    static void run(String name, Check check) {
        try {
            check.run();
            System.out.println("ok   " + name);
        } catch (Throwable t) {
            failures++;
            System.out.println("FAIL " + name + ": " + t);
        }
    }

    static void require(boolean ok, String message) {
        if (!ok) {
            throw new AssertionError(message);
        }
    }

    static final Descriptor DESCRIPTOR = new Descriptor(
            new Identity("java/test", "r1"),
            List.of(new Contract("test", "v1", List.of(
                    new Operation("echo"), new Operation("boom"), new Operation("busy"), new Operation("wait")))));

    static Guest guest() throws GuestException {
        return new Guest(DESCRIPTOR, call -> {
            switch (call.operation()) {
                case "boom":
                    throw new IllegalStateException("secret");
                case "busy":
                    throw new RemoteError("busy", "try later", 10);
                case "wait":
                    while (true) {
                        call.checkDeadline();
                        Thread.sleep(1);
                    }
                default:
                    return call.payload();
            }
        });
    }

    static byte[] request(String operation, String payload, String deadline) {
        String body = "{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"1\",\"plugin\":{\"id\":\"java/test\",\"revision\":\"r1\"},"
                + "\"contract\":{\"name\":\"test\",\"version\":\"v1\"},\"operation\":\"" + operation
                + "\",\"deadline\":\"" + deadline + "\"" + (payload == null ? "" : ",\"payload\":" + payload) + "}";
        return body.getBytes(StandardCharsets.UTF_8);
    }

    static byte[] request(String operation, String payload) {
        return request(operation, payload, "2099-01-01T00:00:00Z");
    }

    static String text(byte[] data) {
        return new String(data, StandardCharsets.UTF_8);
    }

    static void descriptor() throws Exception {
        try (Guest g = guest()) {
            String json = text(g.descriptorJson());
            require(json.contains("\"apiVersion\":\"ext.io.pc/v1\""), json);
            require(json.contains("\"id\":\"java/test\"") && json.contains("\"name\":\"echo\""), json);
        }
    }

    static void echoKeepsNumbers() throws Exception {
        String payload = "{\"n\":1.10,\"big\":12345678901234567890,\"s\":\"é\\n\",\"list\":[1,{\"x\":null}]}";
        try (Guest g = guest()) {
            String response = text(g.invoke(request("echo", payload)));
            require(response.contains("\"payload\":" + payload), response);
            require(response.contains("\"id\":\"1\""), response);
        }
    }

    static void absentPayload() throws Exception {
        try (Guest g = guest()) {
            require(text(g.invoke(request("echo", null))).contains("\"payload\":null"), "absent payload");
        }
    }

    static void publicError() throws Exception {
        try (Guest g = guest()) {
            String response = text(g.invoke(request("busy", null)));
            require(response.contains("\"code\":\"busy\"") && response.contains("\"retryAfterMilliseconds\":10"), response);
            require(!response.contains("payload"), response);
        }
    }

    static void privateError() throws Exception {
        try (Guest g = guest()) {
            String response = text(g.invoke(request("boom", null)));
            require(response.contains("\"code\":\"operation_failed\""), response);
            require(!response.contains("secret"), response);
        }
    }

    static void outsideDescriptor() throws Exception {
        try (Guest g = guest()) {
            require(text(g.invoke(request("missing", null))).contains("invalid_request"), "rejected");
        }
    }

    static void malformed() throws Exception {
        try (Guest g = guest()) {
            try {
                g.invoke("{".getBytes(StandardCharsets.UTF_8));
                throw new AssertionError("accepted");
            } catch (GuestException expected) {
                require(expected.status() != 0, "status");
            }
        }
    }

    static void expired() throws Exception {
        try (Guest g = guest()) {
            String response = text(g.invoke(request("echo", "1", "2001-01-01T00:00:00Z")));
            require(response.contains("operation_failed"), response);
        }
    }

    static void waitStops() throws Exception {
        try (Guest g = guest()) {
            long started = System.nanoTime();
            String response = text(g.invoke(request("wait", null), 80));
            require((System.nanoTime() - started) / 1_000_000 < 2000, "took too long");
            require(response.contains("operation_failed"), response);
        }
    }

    static void concurrent() throws Exception {
        try (Guest g = guest()) {
            AtomicInteger bad = new AtomicInteger();
            Thread[] threads = new Thread[8];
            for (int t = 0; t < threads.length; t++) {
                final int base = t * 100;
                threads[t] = new Thread(() -> {
                    for (int i = 0; i < 100; i++) {
                        try {
                            String response = text(g.invoke(request("echo", Integer.toString(base + i))));
                            if (!response.contains("\"payload\":" + (base + i))) {
                                bad.incrementAndGet();
                            }
                        } catch (Exception e) {
                            bad.incrementAndGet();
                        }
                    }
                });
                threads[t].start();
            }
            for (Thread thread : threads) {
                thread.join();
            }
            require(bad.get() == 0, bad.get() + " bad responses");
        }
    }

    static void closed() throws Exception {
        Guest g = guest();
        g.close();
        g.close();
        try {
            g.invoke(request("echo", "1"));
            throw new AssertionError("call after close succeeded");
        } catch (GuestException expected) {
            require(expected.status() == 5, "closed status " + expected.status());
        }
    }

    static final String HELLO = "{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"hello\",\"operation\":\"session.hello\","
            + "\"deadline\":\"2099-01-01T00:00:00Z\"}";

    static void jsonLine() throws Exception {
        String input = HELLO + "\n" + text(request("echo", "{\"v\":7}")) + "\n";
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        try (Guest g = guest()) {
            JsonLine.serve(g, new ByteArrayInputStream(input.getBytes(StandardCharsets.UTF_8)), out);
        }
        String[] lines = text(out.toByteArray()).split("\n");
        require(lines.length == 2, "lines: " + lines.length);
        require(lines[0].startsWith("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"hello\",\"payload\":{")
                && lines[0].contains("\"id\":\"java/test\""), lines[0]);
        require(lines[1].contains("\"payload\":{\"v\":7}"), lines[1]);
    }

    static void jsonLineRejects() throws Exception {
        List<String> bad = List.of(
                "{\"x\":1,\"x\":2}", "{} {}", "{\"x\":}", "[1,]", "{\"x\":1,\"\\u0078\":2}",
                HELLO.replace("session.hello", "plugin.other"),
                HELLO.replace("\"hello\"", "\"other\""),
                HELLO.replace("2099-01-01T00:00:00Z", "2001-01-01T00:00:00Z"),
                HELLO.replace("}", ",\"extra\":1}"));
        for (String frame : bad) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            try (Guest g = guest()) {
                JsonLine.serve(g, new ByteArrayInputStream((frame + "\n").getBytes(StandardCharsets.UTF_8)), out);
                throw new AssertionError("accepted " + frame);
            } catch (IOException expected) {
                require(out.size() == 0, "wrote output for " + frame);
            }
        }
    }
}
