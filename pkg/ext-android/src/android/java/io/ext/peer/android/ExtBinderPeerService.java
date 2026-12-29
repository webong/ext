package io.ext.peer.android;

import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.os.Binder;
import android.os.IBinder;
import android.os.Parcel;
import android.os.ParcelFileDescriptor;
import android.os.Parcelable;
import android.os.RemoteException;
import io.ext.guest.Guest;
import io.ext.guest.GuestException;
import io.ext.guest.JsonLine;
import io.ext.peer.MobilePeerException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Android Bound Service base class exporting an {@code ext.io.pc/v1} {@link Guest}.
 * Verifies {@link Binder#getCallingUid()} and APK signing certificates on every
 * transaction, supports BAL-safe {@link PendingIntent} approval challenges, and
 * upgrades {@code TX_OPEN_SESSION} to a {@link ParcelFileDescriptor} socketpair
 * running {@link JsonLine}.
 */
public abstract class ExtBinderPeerService extends Service {
    public static final class Decision {
        final int status;
        final PendingIntent approvalIntent;
        final String code;
        final String message;

        private Decision(int status, PendingIntent approvalIntent, String code, String message) {
            this.status = status;
            this.approvalIntent = approvalIntent;
            this.code = code;
            this.message = message;
        }

        public static Decision allow() {
            return new Decision(ExtPeerContract.STATUS_OK, null, null, null);
        }

        public static Decision requireApproval(PendingIntent approvalIntent) {
            if (approvalIntent == null) throw new IllegalArgumentException("approvalIntent required");
            return new Decision(ExtPeerContract.STATUS_APPROVAL_REQUIRED, approvalIntent, "denied", "approval required");
        }

        /**
         * Refuses the call with {@code code}, one of {@link MobilePeerException}'s codes
         * ({@code denied} when it is null or not one of them), which the caller gets as its status.
         */
        public static Decision deny(String code, String message) {
            boolean known = code != null && MobilePeerException.codeName(MobilePeerException.fromCode(code)).equals(code);
            return new Decision(
                    ExtPeerContract.STATUS_ERROR,
                    null,
                    known ? code : "denied",
                    message == null ? "peer call denied" : message);
        }
    }

    private final ExecutorService sessions = Executors.newCachedThreadPool(r -> {
        Thread t = new Thread(r, "ext-binder-session");
        t.setDaemon(true);
        return t;
    });

    private final IBinder binder = new PeerBinder();

    protected abstract Guest guest();

    protected abstract Decision authorize(PeerCaller caller, byte[] requestOrNull, boolean streaming);

    @Override
    public IBinder onBind(Intent intent) {
        return binder;
    }

    @Override
    public void onDestroy() {
        sessions.shutdownNow();
        super.onDestroy();
    }

    private final class PeerBinder extends Binder {
        @Override
        protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) throws RemoteException {
            if (code == ExtPeerContract.TX_DESCRIPTOR) {
                data.enforceInterface(ExtPeerContract.INTERFACE_DESCRIPTOR);
                PeerCaller caller = PeerCaller.resolve(getPackageManager(), Binder.getCallingUid());
                Decision decision = authorize(caller, null, false);
                reply.writeNoException();
                if (decision.status != ExtPeerContract.STATUS_OK) {
                    writeDecisionError(reply, decision);
                    return true;
                }
                try {
                    byte[] desc = guest().descriptorJson();
                    reply.writeInt(ExtPeerContract.STATUS_OK);
                    reply.writeByteArray(desc);
                } catch (GuestException e) {
                    writeError(reply, engineCode(e), "failed to read descriptor");
                }
                return true;
            }
            if (code == ExtPeerContract.TX_INVOKE) {
                data.enforceInterface(ExtPeerContract.INTERFACE_DESCRIPTOR);
                byte[] request = data.createByteArray();
                reply.writeNoException();
                if (request == null || request.length > ExtPeerContract.MAX_BINDER_BYTES) {
                    writeError(reply, "invalid", "request exceeds binder limit");
                    return true;
                }
                PeerCaller caller = PeerCaller.resolve(getPackageManager(), Binder.getCallingUid());
                Decision decision = authorize(caller, request, false);
                if (decision.status != ExtPeerContract.STATUS_OK) {
                    writeDecisionError(reply, decision);
                    return true;
                }
                try {
                    byte[] response = guest().invoke(request, 5_000);
                    if (response.length > ExtPeerContract.MAX_BINDER_BYTES) {
                        writeError(reply, "too_large", "response exceeds binder limit; use openSession");
                    } else {
                        reply.writeInt(ExtPeerContract.STATUS_OK);
                        reply.writeByteArray(response);
                    }
                } catch (GuestException e) {
                    writeError(reply, engineCode(e), "guest invocation failed");
                }
                return true;
            }
            if (code == ExtPeerContract.TX_OPEN_SESSION) {
                data.enforceInterface(ExtPeerContract.INTERFACE_DESCRIPTOR);
                byte[] options = data.createByteArray();
                reply.writeNoException();
                PeerCaller caller = PeerCaller.resolve(getPackageManager(), Binder.getCallingUid());
                Decision decision = authorize(caller, options, true);
                if (decision.status != ExtPeerContract.STATUS_OK) {
                    writeDecisionError(reply, decision);
                    return true;
                }
                ParcelFileDescriptor[] pair;
                try {
                    pair = ParcelFileDescriptor.createSocketPair();
                } catch (IOException e) {
                    writeError(reply, "io", "failed to create socket pair");
                    return true;
                }
                final ParcelFileDescriptor serverEnd = pair[0];
                final ParcelFileDescriptor clientEnd = pair[1];
                final Guest activeGuest = guest();
                sessions.submit(() -> {
                    try (ParcelFileDescriptor fd = serverEnd;
                         InputStream in = new ParcelFileDescriptor.AutoCloseInputStream(fd);
                         OutputStream out = new ParcelFileDescriptor.AutoCloseOutputStream(fd)) {
                        JsonLine.serve(activeGuest, in, out);
                    } catch (IOException | GuestException ignored) {
                        // Socket EOF or protocol failure ends this session cleanly.
                    }
                });
                reply.writeInt(ExtPeerContract.STATUS_OK);
                clientEnd.writeToParcel(reply, Parcelable.PARCELABLE_WRITE_RETURN_VALUE);
                return true;
            }
            return super.onTransact(code, data, reply, flags);
        }
    }

    private static void writeDecisionError(Parcel reply, Decision decision) {
        if (decision.status == ExtPeerContract.STATUS_APPROVAL_REQUIRED && decision.approvalIntent != null) {
            reply.writeInt(ExtPeerContract.STATUS_APPROVAL_REQUIRED);
            decision.approvalIntent.writeToParcel(reply, 0);
        } else {
            writeError(reply, decision.code, decision.message);
        }
    }

    /** The engine's refusal as a code of the shared vocabulary, so the caller sees what happened. */
    private static String engineCode(GuestException e) {
        return MobilePeerException.codeName(MobilePeerException.fromEngineStatus(e.status()));
    }

    private static void writeError(Parcel reply, String code, String message) {
        reply.writeInt(ExtPeerContract.STATUS_ERROR);
        reply.writeString(code);
        reply.writeString(message);
    }
}
