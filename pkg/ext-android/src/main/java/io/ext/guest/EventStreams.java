package io.ext.guest;

import java.lang.ref.WeakReference;
import java.nio.charset.StandardCharsets;
import java.time.Duration;
import java.util.List;

/**
 * Event streams ({@code ext.stream/v2}, docs/adr-event-streams.md): work that outlives one call, whose
 * items are numbered and kept until the host acknowledges them, and that takes input and a stop from the
 * host. The rules are the engine's.
 *
 * <p>List {@link #CONTRACT} in the descriptor's contracts and {@link #SIGNAL} in its {@code reverse}, and
 * give {@link #handle} the contract's calls. On a connection that carries frames ({@link JsonLine}) the
 * guest signals the host when a stream has something; elsewhere the host waits in the guest.
 *
 * <p>Close it when the guest is done, or its streams, and what they hold, stay.
 */
public final class EventStreams implements AutoCloseable {
    /** For {@link Descriptor#contracts()}. */
    public static final Contract CONTRACT = new Contract("ext.stream", "v2",
            List.of(new Operation("open"), new Operation("read"), new Operation("send"), new Operation("stop"), new Operation("close")));
    /** For {@link Descriptor#reverse()}: how the guest tells the host that a stream has something. */
    public static final Contract SIGNAL = new Contract("ext.stream.signal", "v2", List.of(new Operation("ready")));

    static final String FAILED = "failed";
    static final String FAILED_MESSAGE = "the stream's work failed";
    private static final int CLOSED = 5;
    private static final byte[] HOST = "host".getBytes(StandardCharsets.UTF_8);

    /** Starts a stream from its parameters (JSON text): checks them and returns its work. */
    @FunctionalInterface
    public interface Opener {
        /** A {@link RemoteError} it throws reaches the host. */
        Work open(Call call, byte[] parameters) throws Exception;
    }

    /** What a stream does, on a daemon thread of its own, until it returns. */
    @FunctionalInterface
    public interface Work {
        /**
         * A {@link RemoteError} is what the host sees of a failure; of any other throwable the host sees
         * only that the work failed. {@code STOPPED} and {@code CLOSED}, which the stream's own methods
         * throw, are no failure.
         */
        void run(EventStream stream) throws Exception;
    }

    /** Names the subject a call acts for, from what the host vouches for, in at most 256 bytes. */
    @FunctionalInterface
    public interface Scope {
        String of(Call call) throws Exception;
    }

    /** What the streams outlive. */
    public enum Lifetime { SESSION, PROCESS, DURABLE }

    /** The bounds of a set of streams. */
    public static final class Options {
        private int capacity = 16;
        private int maxItems = 1024;
        private int maxInputs = 64;
        private long maxBytes = 4 << 20;
        private Lifetime lifetime = Lifetime.SESSION;
        private Scope scope;

        /** The streams open at once, 1 to 1024 (16). A finished one counts until the host closes it. */
        public Options capacity(int value) {
            capacity = value;
            return this;
        }

        /** The items one stream keeps for the host (1024); at the limit its work waits. */
        public Options maxItems(int value) {
            maxItems = value;
            return this;
        }

        /** The inputs one stream keeps for its work (64); beyond them the host is told {@code busy}. */
        public Options maxInputs(int value) {
            maxInputs = value;
            return this;
        }

        /** The bytes of the items, and of the inputs, one stream keeps (4 MiB); at least 1 MiB. */
        public Options maxBytes(long value) {
            maxBytes = value;
            return this;
        }

        public Options lifetime(Lifetime value) {
            lifetime = value;
            return this;
        }

        /** Only the scope that opened a stream reaches it. Without one, every call is the one host's. */
        public Options scope(Scope value) {
            scope = value;
            return this;
        }
    }

    private final Core core;

    public EventStreams(Opener opener) throws GuestException {
        this(new Options(), opener);
    }

    /** Throws {@link GuestException} for a bound out of range. */
    public EventStreams(Options options, Opener opener) throws GuestException {
        core = new Core(options, opener);
    }

    /** Whether {@link #handle} answers the call. */
    public boolean serves(Call call) {
        return CONTRACT.name().equals(call.contract().name()) && CONTRACT.version().equals(call.contract().version());
    }

    /** Answers one call of {@code ext.stream/v2}. */
    public byte[] handle(Call call) throws Exception {
        return core.handle(call);
    }

    /** As {@link #close(Duration)}, waiting up to five seconds. */
    @Override
    public void close() {
        close(Duration.ofSeconds(5));
    }

    /**
     * Closes every stream, which stops its work, and refuses new ones. Waits up to {@code timeout} for
     * the work to return, or until interrupted; false when some still runs, which is then left to itself.
     */
    public boolean close(Duration timeout) {
        return core.close(timeout);
    }

    /** The call behind an open, which the engine hands back to {@link Core#begin}. */
    private static final class Opening {
        final Call call;
        Exception failure;

        Opening(Call call) {
            this.call = call;
        }
    }

    /** What the engine calls. It holds this until the last work has returned. */
    static final class Core {
        private final Opener opener;
        private final Scope scope;
        private final Object lock = new Object();
        private long handle; // 0 once destroyed
        private int calls;
        private boolean closing;
        private WeakReference<Connection> connection = new WeakReference<>(null); // the session that asked last

        Core(Options o, Opener opener) throws GuestException {
            if (o.maxItems <= 0 || o.maxInputs <= 0 || o.maxBytes <= 0 || o.maxBytes > Integer.MAX_VALUE) {
                throw new GuestException(1); // EXT_PLEDGE_INVALID
            }
            this.opener = opener;
            this.scope = o.scope;
            handle = NativeEngine.streamsCreate(this, EventStream.class, o.capacity, o.maxItems, o.maxInputs, o.maxBytes,
                    o.lifetime.name().toLowerCase(java.util.Locale.ROOT).getBytes(StandardCharsets.UTF_8));
        }

        /** Called by the engine during an open: starts the work, or returns null and says why in {@code state}. */
        EventStream begin(long stream, byte[] id, byte[] parameters, Object state) {
            Opening opening = (Opening) state;
            try {
                Work work = opener.open(opening.call, parameters);
                EventStream made = new EventStream(stream, new String(id, StandardCharsets.UTF_8));
                Thread thread = new Thread(() -> run(work, made), "ext-event-stream");
                thread.setDaemon(true);
                thread.start();
                return made;
            } catch (Exception e) {
                opening.failure = e;
            } catch (Throwable t) {
                opening.failure = new IllegalStateException(t);
            }
            return null;
        }

        private static void run(Work work, EventStream stream) {
            String code = null;
            String message = null;
            try {
                work.run(stream);
            } catch (RemoteError e) {
                code = e.code() == null ? "" : e.code();
                message = e.getMessage();
            } catch (EventStreamException e) {
                boolean over = e.code() == EventStreamException.Code.STOPPED || e.code() == EventStreamException.Code.CLOSED;
                code = over ? null : FAILED;
                message = FAILED_MESSAGE;
            } catch (Throwable t) {
                code = FAILED;
                message = FAILED_MESSAGE;
            } finally {
                stream.finish(code, message);
            }
        }

        /** Called by the engine. A hint: when it is lost the host asks on its timer. */
        void ready(byte[] id) {
            Connection to;
            synchronized (lock) {
                to = connection.get();
            }
            if (to != null) {
                String payload = "{\"id\":\"" + new String(id, StandardCharsets.UTF_8) + "\"}";
                to.signal(new ContractRef(SIGNAL.name(), SIGNAL.version()), "ready", payload.getBytes(StandardCharsets.UTF_8));
            }
        }

        byte[] handle(Call call) throws Exception {
            byte[] subject = scope == null ? HOST : scope.of(call).getBytes(StandardCharsets.UTF_8);
            long live;
            synchronized (lock) {
                if (closing) {
                    throw refusal(CLOSED);
                }
                calls++;
                live = handle;
                Connection current = call.connection();
                if (current != null && current != connection.get()) {
                    connection = new WeakReference<>(current);
                }
            }
            Opening opening = new Opening(call);
            try {
                return NativeEngine.streamsCall(live, subject, call.operation().getBytes(StandardCharsets.UTF_8), call.payload(),
                        (int) Math.max(1, Math.min(30_000, call.remainingMilliseconds())), opening);
            } catch (GuestException e) {
                throw opening.failure == null ? refusal(e.status()) : opening.failure;
            } finally {
                synchronized (lock) {
                    calls--;
                    lock.notifyAll();
                }
            }
        }

        private static Exception refusal(int status) {
            if (status == CLOSED) {
                return new RemoteError("closed", "the guest is closing");
            }
            byte[] name = NativeEngine.streamsError(status);
            if (name == null) {
                return new GuestException(status);
            }
            String code = new String(name, StandardCharsets.UTF_8);
            return new RemoteError(code, switch (code) {
                case "denied" -> "stream access denied";
                case "not_found" -> "no such stream";
                case "stale" -> "the position is forgotten, or the work has ended";
                case "busy" -> "too many streams are open, or the stream's input is full";
                default -> "invalid stream request";
            });
        }

        boolean close(Duration timeout) {
            long end = System.nanoTime() + Math.min(timeout.toMillis(), Integer.MAX_VALUE) * 1_000_000L;
            synchronized (lock) {
                if (handle == 0) {
                    return true;
                }
                closing = true;
                calls++; // keeps the set while its hooks run
            }
            NativeEngine.streamsClose(handle);
            synchronized (lock) {
                calls--;
                while (handle != 0) {
                    if (calls == 0 && NativeEngine.streamsDestroy(handle)) {
                        handle = 0;
                        break;
                    }
                    if (System.nanoTime() - end >= 0) {
                        return false;
                    }
                    try {
                        lock.wait(2);
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();
                        return false;
                    }
                }
                return true;
            }
        }
    }
}
