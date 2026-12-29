package io.ext.peer.android;

import android.app.PendingIntent;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.IBinder;
import android.os.Parcel;
import android.os.ParcelFileDescriptor;
import android.os.RemoteException;
import io.ext.peer.MobilePeerException;
import io.ext.guest.EngineServices;
import io.ext.guest.GuestException;
import java.io.BufferedReader;
import java.io.Closeable;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.time.Instant;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;

/**
 * Client for {@link ExtBinderPeerService}. Verifies the target package's pinned
 * APK signing certificate SHA-256 before binding, validates the live descriptor
 * against an optional pin via C {@code descriptor.match}, surfaces BAL-safe
 * {@link ApprovalRequiredException}, and supports full {@code JsonLine} streaming
 * over a {@link ParcelFileDescriptor} socketpair.
 */
public final class ExtBinderPeerClient implements Closeable {
    public static final class ApprovalRequiredException extends Exception {
        private static final long serialVersionUID = 1L;
        private final PendingIntent approvalIntent;

        public ApprovalRequiredException(PendingIntent approvalIntent) {
            super("approval required");
            this.approvalIntent = approvalIntent;
        }

        public PendingIntent approvalIntent() {
            return approvalIntent;
        }
    }

    public static final class BoundJsonLineSession implements Closeable {
        private final ParcelFileDescriptor fd;
        private final BufferedReader reader;
        private final OutputStream out;
        private final byte[] descriptorJSON;

        BoundJsonLineSession(ParcelFileDescriptor fd) throws IOException, MobilePeerException {
            this.fd = fd;
            InputStream in = new ParcelFileDescriptor.AutoCloseInputStream(fd);
            this.reader = new BufferedReader(new InputStreamReader(in, StandardCharsets.UTF_8));
            this.out = new ParcelFileDescriptor.AutoCloseOutputStream(fd);
            String deadline = Instant.now().plusSeconds(10).toString();
            String hello = "{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"hello\",\"operation\":\"session.hello\",\"deadline\":\""
                    + deadline + "\"}\n";
            out.write(hello.getBytes(StandardCharsets.UTF_8));
            out.flush();
            String line = reader.readLine();
            if (line == null) {
                close();
                throw new MobilePeerException(MobilePeerException.CLOSED);
            }
            this.descriptorJSON = line.getBytes(StandardCharsets.UTF_8);
        }

        public byte[] descriptorResponse() {
            return descriptorJSON.clone();
        }

        public synchronized byte[] invoke(byte[] requestJSON) throws IOException, MobilePeerException {
            out.write(requestJSON);
            out.write('\n');
            out.flush();
            String line = reader.readLine();
            if (line == null) {
                throw new MobilePeerException(MobilePeerException.CLOSED);
            }
            return line.getBytes(StandardCharsets.UTF_8);
        }

        @Override
        public void close() {
            try {
                out.close();
            } catch (IOException ignored) {}
            try {
                reader.close();
            } catch (IOException ignored) {}
            try {
                fd.close();
            } catch (IOException ignored) {}
        }
    }

    private final Context context;
    private final ServiceConnection connection;
    private final IBinder remote;

    private ExtBinderPeerClient(Context context, ServiceConnection connection, IBinder remote) {
        this.context = context;
        this.connection = connection;
        this.remote = remote;
    }

    public static ExtBinderPeerClient connect(
            Context context,
            String packageName,
            String serviceClass,
            String expectedSigningCertSha256,
            byte[] expectedDescriptorJSON,
            long timeoutMillis) throws MobilePeerException, ApprovalRequiredException {
        String pinned = expectedSigningCertSha256 == null ? "" : expectedSigningCertSha256.toLowerCase(Locale.ROOT);
        Set<String> actualCerts = PeerCaller.signingCertDigests(context.getPackageManager(), packageName);
        if (pinned.isEmpty() || !actualCerts.contains(pinned)) {
            throw new MobilePeerException(MobilePeerException.DENIED);
        }
        Intent intent = new Intent(ExtPeerContract.ACTION_PEER_V1);
        intent.setComponent(new ComponentName(packageName, serviceClass));
        CompletableFuture<IBinder> future = new CompletableFuture<>();
        ServiceConnection conn = new ServiceConnection() {
            @Override
            public void onServiceConnected(ComponentName name, IBinder service) {
                future.complete(service);
            }

            @Override
            public void onServiceDisconnected(ComponentName name) {
                future.completeExceptionally(new MobilePeerException(MobilePeerException.CLOSED));
            }
        };
        boolean bound = context.bindService(intent, conn, Context.BIND_AUTO_CREATE);
        if (!bound) {
            throw new MobilePeerException(MobilePeerException.NOT_FOUND);
        }
        IBinder remote;
        try {
            remote = future.get(Math.max(100L, timeoutMillis), TimeUnit.MILLISECONDS);
        } catch (TimeoutException e) {
            context.unbindService(conn);
            throw new MobilePeerException(MobilePeerException.TIMEOUT);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            context.unbindService(conn);
            throw new MobilePeerException(MobilePeerException.CLOSED);
        } catch (ExecutionException e) {
            context.unbindService(conn);
            throw new MobilePeerException(MobilePeerException.CLOSED);
        }
        ExtBinderPeerClient client = new ExtBinderPeerClient(context, conn, remote);
        if (expectedDescriptorJSON != null) {
            byte[] live = client.descriptor();
            String input = "{\"selected\":" + new String(expectedDescriptorJSON, StandardCharsets.UTF_8)
                    + ",\"actual\":" + new String(live, StandardCharsets.UTF_8) + "}";
            try {
                EngineServices.call("descriptor.match", input.getBytes(StandardCharsets.UTF_8));
            } catch (GuestException e) {
                client.close();
                throw new MobilePeerException(e.status());
            }
        }
        return client;
    }

    public byte[] descriptor() throws MobilePeerException, ApprovalRequiredException {
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(ExtPeerContract.INTERFACE_DESCRIPTOR);
            remote.transact(ExtPeerContract.TX_DESCRIPTOR, data, reply, 0);
            reply.readException();
            int status = reply.readInt();
            if (status == ExtPeerContract.STATUS_APPROVAL_REQUIRED) {
                throw new ApprovalRequiredException(PendingIntent.CREATOR.createFromParcel(reply));
            }
            if (status != ExtPeerContract.STATUS_OK) {
                throw refused(reply, status);
            }
            byte[] out = reply.createByteArray();
            if (out == null) throw new MobilePeerException(MobilePeerException.INVALID);
            return out;
        } catch (RemoteException e) {
            throw new MobilePeerException(MobilePeerException.CLOSED);
        } finally {
            reply.recycle();
            data.recycle();
        }
    }

    public byte[] invoke(byte[] request) throws MobilePeerException, ApprovalRequiredException {
        if (request == null || request.length > ExtPeerContract.MAX_BINDER_BYTES) {
            throw new MobilePeerException(MobilePeerException.INVALID);
        }
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(ExtPeerContract.INTERFACE_DESCRIPTOR);
            data.writeByteArray(request);
            remote.transact(ExtPeerContract.TX_INVOKE, data, reply, 0);
            reply.readException();
            int status = reply.readInt();
            if (status == ExtPeerContract.STATUS_APPROVAL_REQUIRED) {
                throw new ApprovalRequiredException(PendingIntent.CREATOR.createFromParcel(reply));
            }
            if (status != ExtPeerContract.STATUS_OK) {
                throw refused(reply, status);
            }
            byte[] out = reply.createByteArray();
            if (out == null) throw new MobilePeerException(MobilePeerException.INVALID);
            return out;
        } catch (RemoteException e) {
            throw new MobilePeerException(MobilePeerException.CLOSED);
        } finally {
            reply.recycle();
            data.recycle();
        }
    }

    public BoundJsonLineSession openSession(byte[] options) throws MobilePeerException, ApprovalRequiredException {
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(ExtPeerContract.INTERFACE_DESCRIPTOR);
            data.writeByteArray(options);
            remote.transact(ExtPeerContract.TX_OPEN_SESSION, data, reply, 0);
            reply.readException();
            int status = reply.readInt();
            if (status == ExtPeerContract.STATUS_APPROVAL_REQUIRED) {
                throw new ApprovalRequiredException(PendingIntent.CREATOR.createFromParcel(reply));
            }
            if (status != ExtPeerContract.STATUS_OK) {
                throw refused(reply, status);
            }
            ParcelFileDescriptor fd = ParcelFileDescriptor.CREATOR.createFromParcel(reply);
            return new BoundJsonLineSession(fd);
        } catch (RemoteException | IOException e) {
            throw new MobilePeerException(MobilePeerException.IO);
        } finally {
            reply.recycle();
            data.recycle();
        }
    }

    /**
     * The provider's refusal with the code it gave (denied, too_large, busy...), so a caller can
     * tell "not allowed" from "use a session" or "try again"; a status the transport does not
     * define is invalid.
     */
    private static MobilePeerException refused(Parcel reply, int status) {
        if (status != ExtPeerContract.STATUS_ERROR) {
            return new MobilePeerException(MobilePeerException.INVALID);
        }
        return new MobilePeerException(MobilePeerException.fromCode(reply.readString()));
    }

    @Override
    public void close() {
        context.unbindService(connection);
    }
}
