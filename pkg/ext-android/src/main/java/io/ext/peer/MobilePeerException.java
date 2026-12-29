package io.ext.peer;

/**
 * Typed failure for mobile handoff, binding validation, paired session sockets,
 * policy-filtered selection and a provider's answer over Binder. Never carries
 * tokens, URLs, or secrets.
 *
 * <p>Statuses below 100 are the engine's ({@code ext_pledge_status}); {@link #CRYPTO},
 * {@link #BUSY} and {@link #TOO_LARGE} are codes the engine has no status for. A code
 * crosses a process as its {@link #codeName name} and comes back with {@link #fromCode}.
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
    public static final int CANCELED = 12;
    public static final int EXPIRED = 17;
    public static final int CRYPTO = 100;
    public static final int BUSY = 101;
    public static final int TOO_LARGE = 102;

    private static final int[] NAMED = {
        INVALID, DENIED, MISMATCH, UNSUPPORTED, CLOSED, TIMEOUT, IO, NOT_FOUND, AMBIGUOUS,
        CANCELED, EXPIRED, CRYPTO, BUSY, TOO_LARGE,
    };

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
            case CANCELED -> "canceled";
            case EXPIRED -> "expired";
            case CRYPTO -> "crypto";
            case BUSY -> "busy";
            case TOO_LARGE -> "too_large";
            default -> "status_" + status;
        };
    }

    /** The status a code names, or {@link #IO} for a code this vocabulary does not have. */
    public static int fromCode(String code) {
        for (int status : NAMED) {
            if (codeName(status).equals(code)) return status;
        }
        return IO;
    }

    /**
     * The status for an engine status: the engine's own where this vocabulary names it,
     * {@link #BUSY} while the engine is draining, updating or at capacity, and {@link #IO}
     * for the rest.
     */
    public static int fromEngineStatus(int status) {
        return switch (status) {
            case INVALID, DENIED, MISMATCH, UNSUPPORTED, CLOSED, TIMEOUT, IO, NOT_FOUND, AMBIGUOUS,
                    CANCELED, EXPIRED -> status;
            case 9, 13, 14 -> BUSY; // EXT_PLEDGE_DRAINING, EXT_PLEDGE_UPDATING, EXT_PLEDGE_CAPACITY
            default -> IO;
        };
    }
}
