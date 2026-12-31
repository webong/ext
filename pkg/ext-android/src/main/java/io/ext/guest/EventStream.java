package io.ext.guest;

import java.nio.charset.StandardCharsets;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.TimeUnit;

/**
 * The work's side of one event stream ({@link EventStreams}). It may be used from several threads.
 * Once the work has returned every method throws {@link EventStreamException.Code#CLOSED}. A thread
 * that waits here can be interrupted.
 */
public final class EventStream {
    // How often a thread that waits looks for an interrupt and for the end of the work.
    private static final int SLICE_MILLIS = 100;
    private static final int OK = 0;
    private static final int INVALID = 1;
    private static final int CLOSED = 5;
    private static final int TIMEOUT = 6;
    private static final int CANCELED = 12;
    private static final int CAPACITY = 14;

    private final String id;
    private final long handle;
    private final Object lock = new Object();
    private List<Runnable> hooks = new ArrayList<>();
    private int users;
    private boolean over;
    private boolean asked;
    private boolean told;

    EventStream(long handle, String id) {
        this.handle = handle;
        this.id = id;
    }

    public String id() {
        return id;
    }

    /**
     * Adds one item, any JSON value. While the stream keeps as many as it may, this waits for the host
     * to acknowledge some, so the work slows to the host's pace. A stopped stream may still be written
     * to.
     */
    public void write(byte[] json) throws EventStreamException, InterruptedException {
        write(json, null);
    }

    /** As {@link #write(byte[])}, waiting at most {@code timeout}: then {@code FULL}, with nothing added. */
    public void write(byte[] json, Duration timeout) throws EventStreamException, InterruptedException {
        await(timeout, EventStreamException.Code.FULL, wait -> {
            int status = NativeEngine.streamWrite(handle, json, wait);
            return switch (status) {
                case OK -> json;
                case CAPACITY -> null;
                default -> throw failure(status);
            };
        });
    }

    /** Takes the next value the host sent, waiting for one. */
    public byte[] input() throws EventStreamException, InterruptedException {
        return input(null);
    }

    /** As {@link #input()}, waiting at most {@code timeout}: then {@code EMPTY}. */
    public byte[] input(Duration timeout) throws EventStreamException, InterruptedException {
        int[] status = new int[1];
        return await(timeout, EventStreamException.Code.EMPTY, wait -> {
            byte[] value = NativeEngine.streamInput(handle, wait, status);
            if (value == null && status[0] != TIMEOUT) {
                throw failure(status[0]);
            }
            return value;
        });
    }

    private static EventStreamException failure(int status) {
        return switch (status) {
            case CLOSED -> new EventStreamException(EventStreamException.Code.CLOSED);
            case CANCELED -> new EventStreamException(EventStreamException.Code.STOPPED);
            case INVALID -> new EventStreamException(EventStreamException.Code.INVALID);
            default -> throw new IllegalStateException("engine status " + status);
        };
    }

    /** Whether the host stopped or closed the stream. */
    public boolean isStopping() {
        synchronized (lock) {
            return over ? asked : NativeEngine.streamStopping(handle);
        }
    }

    /**
     * Runs {@code hook} once the host stops or closes the stream, or now if it has, for work that waits
     * in something else (a process to end, a socket to shut). It runs on the thread that serves the
     * host, so it must return promptly. It is dropped unused when the work returns first.
     */
    public void onStop(Runnable hook) {
        synchronized (lock) {
            if (!asked) {
                if (!over) {
                    hooks.add(hook);
                }
                return;
            }
        }
        hook.run();
    }

    /** Called by the engine, once. */
    void stop() {
        List<Runnable> due;
        synchronized (lock) {
            asked = true;
            due = hooks;
            hooks = new ArrayList<>();
        }
        for (Runnable hook : due) {
            try {
                hook.run();
            } catch (RuntimeException e) {
                // One hook's failure keeps no other from running.
            }
        }
    }

    private interface Attempt {
        byte[] run(int waitMillis) throws EventStreamException;
    }

    // Tries until an answer, the timeout or the end of the work. The engine wakes a try as soon as
    // there is something.
    private byte[] await(Duration timeout, EventStreamException.Code late, Attempt attempt)
            throws EventStreamException, InterruptedException {
        synchronized (lock) {
            if (over) {
                throw new EventStreamException(EventStreamException.Code.CLOSED);
            }
            users++;
        }
        try {
            long start = System.nanoTime();
            // A longer wait than a century is for good.
            long most = timeout == null || timeout.toDays() > 36_500 ? Long.MAX_VALUE : Math.max(0, timeout.toNanos());
            while (true) {
                if (Thread.interrupted()) {
                    throw new InterruptedException();
                }
                long left = most == Long.MAX_VALUE ? most : Math.max(0, most - (System.nanoTime() - start));
                boolean last = left <= TimeUnit.MILLISECONDS.toNanos(SLICE_MILLIS);
                byte[] answer = attempt.run(last ? (int) ((left + 999_999) / 1_000_000) : SLICE_MILLIS);
                if (answer != null) {
                    return answer;
                }
                if (last) {
                    throw new EventStreamException(late);
                }
                synchronized (lock) {
                    if (over) {
                        throw new EventStreamException(EventStreamException.Code.CLOSED);
                    }
                }
            }
        } finally {
            synchronized (lock) {
                users--;
                lock.notifyAll();
            }
        }
    }

    /** The work has returned: lets every other thread out, then tells the engine. */
    void finish(String code, String message) {
        boolean interrupted = false;
        synchronized (lock) {
            over = true;
            hooks = new ArrayList<>();
            while (users > 0) {
                try {
                    lock.wait();
                } catch (InterruptedException e) {
                    interrupted = true;
                }
            }
        }
        if (code == null) {
            NativeEngine.streamFinish(handle, null, null);
        } else if (NativeEngine.streamFinish(handle, utf8(code), utf8(message == null ? "" : message)) == INVALID) {
            // An error the wire would refuse must not spoil the read that carries it.
            NativeEngine.streamFinish(handle, utf8(EventStreams.FAILED), utf8(EventStreams.FAILED_MESSAGE));
        }
        synchronized (lock) {
            told = true;
        }
        if (interrupted) {
            Thread.currentThread().interrupt();
        }
    }

    /** The engine knows that the work has returned; for tests. */
    boolean isFinished() {
        synchronized (lock) {
            return told;
        }
    }

    private static byte[] utf8(String text) {
        return text.getBytes(StandardCharsets.UTF_8);
    }
}
