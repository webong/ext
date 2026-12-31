package io.ext.guest;

/**
 * Internal JNI bridge over the guest half of the shared C engine and its package store.
 * Public only so sibling Ext packages ({@code io.ext.store}, {@code io.ext.peer}) can call it.
 */
public final class NativeEngine {
    static {
        // An explicit path wins, for builds that keep the library outside java.library.path.
        String path = System.getenv("EXT_JNI_LIBRARY");
        if (path != null && !path.isEmpty()) {
            System.load(path);
        } else {
            System.loadLibrary("extjni");
        }
    }

    private NativeEngine() {}

    static native long create(byte[] descriptor, int maxCallMilliseconds, Guest guest);

    static native byte[] descriptor(long handle);

    /** {@code state} reaches the handler with the call (the engine's call_user); it may be null. */
    static native byte[] invoke(long handle, byte[] request, int timeoutMilliseconds, Object state);

    /** Strict JSON validation by the engine: depth, UTF-8, duplicate keys, trailing data. */
    public static native int validateJson(byte[] data);

    /**
     * Runs one of the engine's endpoint services ("endpoint.check" or
     * "endpoint.validate") and returns its ext_pledge_status; nothing of the input is
     * returned or thrown, because an endpoint is a credential.
     */
    static native int endpoint(String operation, byte[] input);

    /**
     * Runs a pure engine JSON service via {@code ext_pledge_services_call}. Throws
     * {@link GuestException} with the native status on refusal without copying input.
     */
    static native byte[] service(String operation, byte[] input) throws GuestException;

    static native void destroy(long handle);

    // The addon's side of event streams (EventStreams, EventStream). A set's handle lives until
    // streamsDestroy says true; a stream's until streamFinish has taken its end. The work of a
    // stream calls its functions, whose int answers are ext_pledge_status values.
    static native long streamsCreate(EventStreams.Core core, Class<EventStream> stream, int capacity, int maxItems, int maxInputs,
            long maxBytes, byte[] lifetime) throws GuestException;

    static native byte[] streamsCall(long handle, byte[] scope, byte[] operation, byte[] payload, int timeoutMilliseconds,
            Object opening) throws GuestException;

    static native byte[] streamsError(int status);

    static native void streamsClose(long handle);

    static native boolean streamsDestroy(long handle);

    static native int streamWrite(long stream, byte[] value, int waitMilliseconds);

    static native byte[] streamInput(long stream, int waitMilliseconds, int[] status);

    static native boolean streamStopping(long stream);

    static native int streamFinish(long stream, byte[] code, byte[] message);

    // The described live-peer object. Android reports EXT_PLEDGE_UNSUPPORTED.
    public static native long peerOpen(byte[] configuration) throws GuestException;
    public static native byte[] peerCall(long handle, String operation, byte[] input) throws GuestException;
    public static native void peerClose(long handle) throws GuestException;

    // The package store (ext_store_*, ext_layered_*). Paths and ids are UTF-8 bytes, because a
    // jstring would reach the engine as modified UTF-8. Every call reports a failure as a
    // GuestException carrying the ext_pledge_status. The handle must stay live for the whole call, and
    // is closed only after the calls in it have returned. The constants are those of the enums
    // in ext_store_jni.c.

    /** How {@link #storePut} puts a package in. */
    public static final int PUT_INSTALL = 0;
    public static final int PUT_UPGRADE = 1;
    public static final int PUT_REPLACE = 2;
    /** The whole-root answers of {@link #storeReport} and {@link #layeredReport}. */
    public static final int REPORT_IDS = 0;
    public static final int REPORT_LIST = 1;
    public static final int REPORT_VERIFY = 2;
    public static final int REPORT_UNVERIFIED = 3;

    public static native long storeOpen(byte[] root, long maxArtifactBytes, int maxTreeFiles, long maxTreeBytes, byte[] manifestPath)
            throws GuestException;

    public static native void storeClose(long handle);
    public static native long storeWriterAcquire(byte[] home) throws GuestException;
    public static native void storeWriterClose(long handle) throws GuestException;

    public static native byte[] storePut(long handle, int how, byte[] source, int flags) throws GuestException;

    /** id may be null (any package); maxArchiveBytes 0 is the engine's default of 512 MiB. */
    public static native byte[] storeInstallArchive(long handle, byte[] archive, byte[] sha256, byte[] id, int flags,
            long maxArchiveBytes) throws GuestException;

    public static native byte[] storeReceipt(long handle, byte[] id) throws GuestException;

    public static native void storeRemove(long handle, byte[] id) throws GuestException;

    public static native byte[] storeLoad(long handle, byte[] id) throws GuestException;

    public static native byte[] storeReport(long handle, int kind) throws GuestException;

    /** The discovery of a reviewed package's entrypoint; {@code os} and {@code arch} may be null. */
    public static native byte[] storeResolve(long handle, byte[] id, byte[] contract, byte[] version, byte[] protocol,
            byte[] reviewedDigest, byte[] os, byte[] arch) throws GuestException;

    public static native long layeredOpen(byte[][] roots, long maxArtifactBytes, int maxTreeFiles, long maxTreeBytes, byte[] manifestPath)
            throws GuestException;

    public static native void layeredClose(long handle);

    /** {@code layer[0]} receives the position of the root that served the package. */
    public static native byte[] layeredLoad(long handle, byte[] id, int[] layer) throws GuestException;

    public static native byte[] layeredReport(long handle, int kind) throws GuestException;
}
