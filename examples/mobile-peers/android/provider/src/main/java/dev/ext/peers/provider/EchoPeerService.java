package dev.ext.peers.provider;

import io.ext.guest.Call;
import io.ext.guest.Contract;
import io.ext.guest.Descriptor;
import io.ext.guest.Guest;
import io.ext.guest.GuestException;
import io.ext.guest.Identity;
import io.ext.guest.Operation;
import io.ext.peer.android.ExtBinderPeerService;
import io.ext.peer.android.PeerCaller;
import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.Set;
import org.json.JSONObject;

/**
 * Serves {@code example.echo/v1} to other apps. Android starts this service when a caller binds,
 * so the provider need not be running: the caller's binding keeps it alive, and Android may stop
 * it once no one is bound.
 */
public final class EchoPeerService extends ExtBinderPeerService {
    private Guest guest;

    @Override
    public void onCreate() {
        super.onCreate();
        try {
            guest = new Guest(
                    new Descriptor(
                            new Identity("dev.ext.peers/echo", "1"),
                            List.of(new Contract("example.echo", "v1", List.of(new Operation("echo"))))),
                    EchoPeerService::echo);
        } catch (GuestException e) {
            throw new IllegalStateException("echo descriptor", e);
        }
    }

    /** Returns {@code text}, {@code times} over (once by default), so an answer can outgrow its question. */
    private static byte[] echo(Call call) throws Exception {
        JSONObject in = new JSONObject(new String(call.payload(), StandardCharsets.UTF_8));
        String text = in.getString("text");
        int times = Math.max(1, Math.min(in.optInt("times", 1), 64));
        StringBuilder out = new StringBuilder(text.length() * times);
        for (int i = 0; i < times; i++) out.append(text);
        return new JSONObject().put("text", out.toString()).toString().getBytes(StandardCharsets.UTF_8);
    }

    @Override
    public void onDestroy() {
        if (guest != null) guest.close();
        super.onDestroy();
    }

    @Override
    protected Guest guest() {
        return guest;
    }

    /**
     * Who may call. Android tells the service the caller's uid, and PeerCaller turns it into the
     * caller's packages and signing certificates; nothing the caller sends can change them. This
     * provider admits apps signed with its own certificate, the policy one developer's apps use
     * between themselves. A provider serving other developers' apps would keep the certificates
     * the user approved, and answer an unknown caller with Decision.requireApproval and a
     * PendingIntent to its own approval screen.
     */
    @Override
    protected Decision authorize(PeerCaller caller, byte[] requestOrNull, boolean streaming) {
        Set<String> mine = PeerCaller.signingCertDigests(getPackageManager(), getPackageName());
        for (String cert : caller.signingCertSha256s()) {
            if (mine.contains(cert)) return Decision.allow();
        }
        return Decision.deny("denied", "caller is not signed by this developer");
    }
}
