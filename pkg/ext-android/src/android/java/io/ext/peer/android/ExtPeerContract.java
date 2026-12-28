package io.ext.peer.android;

import android.os.IBinder;

/** Wire constants for the Android Bound Service peer transport ({@code io.ext.peer.v1}). */
public final class ExtPeerContract {
    public static final String ACTION_PEER_V1 = "io.ext.action.PEER_V1";
    public static final String META_CONTRACTS = "io.ext.peer.CONTRACTS";
    public static final String INTERFACE_DESCRIPTOR = "io.ext.peer.v1.IExtPeer";

    public static final int TX_DESCRIPTOR = IBinder.FIRST_CALL_TRANSACTION;
    public static final int TX_INVOKE = IBinder.FIRST_CALL_TRANSACTION + 1;
    public static final int TX_OPEN_SESSION = IBinder.FIRST_CALL_TRANSACTION + 2;

    public static final int STATUS_OK = 0;
    public static final int STATUS_APPROVAL_REQUIRED = 1;
    public static final int STATUS_ERROR = 2;

    public static final int MAX_BINDER_BYTES = 256 * 1024;

    private ExtPeerContract() {}
}
