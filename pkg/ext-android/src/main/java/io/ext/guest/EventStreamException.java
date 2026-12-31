package io.ext.guest;

/** Why an {@link EventStream} did not do what its work asked. */
public final class EventStreamException extends Exception {
    private static final long serialVersionUID = 1L;

    public enum Code {
        /** Not one JSON value of at most 1 MiB and 60 levels. */
        INVALID,
        /** The stream keeps as many items as it may, and the host acknowledged none in time. */
        FULL,
        /** No input came in time. */
        EMPTY,
        /** No input is left and the host asked the work to end. */
        STOPPED,
        /** The host closed the stream, or its work has returned. */
        CLOSED
    }

    private final Code code;

    EventStreamException(Code code) {
        super(code.name().toLowerCase(java.util.Locale.ROOT));
        this.code = code;
    }

    public Code code() {
        return code;
    }
}
