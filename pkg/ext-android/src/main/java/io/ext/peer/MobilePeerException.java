package io.ext.peer;

/**
 * Typed failure for mobile handoff, binding validation, paired session sockets,
 * and policy-filtered selection. Never carries tokens, URLs, or secrets.
 */
public final class MobilePeerException extends Exception {
    private static final long serialVersionUID = 1L;

    public static final int INVALID = 1;
    public static final int DENIED = 2;
    public static final int MISMATCH = 3;
    public static final int UNSUPPORTED = 4;
    public static final int CLOSED = 5;
    public static final int TIMEOUT = 6;
    public static final int IO = 7;
    public static final int NOT_FOUND = 10;
    public static final int AMBIGUOUS = 11;
    public static final int EXPIRED = 17;
    public static final int CRYPTO = 100;

    private final int status;

    public MobilePeerException(int status) {
        super(codeName(status));
        this.status = status;
    }

    public int status() {
        return status;
    }

    public static String codeName(int status) {
        return switch (status) {
            case INVALID -> "invalid";
            case DENIED -> "denied";
            case MISMATCH -> "mismatch";
            case UNSUPPORTED -> "unsupported";
            case CLOSED -> "closed";
            case TIMEOUT -> "timeout";
            case IO -> "io";
            case NOT_FOUND -> "not_found";
            case AMBIGUOUS -> "ambiguous";
            case EXPIRED -> "expired";
            case CRYPTO -> "crypto";
            default -> "status_" + status;
        };
    }
}
