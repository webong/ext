package dev.ext.handoff.provider;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import io.ext.peer.HandoffPeer;
import io.ext.peer.MobilePeerException;
import java.net.URI;
import java.time.Instant;

/**
 * Opened by a caller's link to https://&lt;domain&gt;/provider/handoff#ext=&lt;sealed request&gt;. It opens the
 * request with the provider's key, asks {@link #authorize} whether this caller may make this call, runs
 * it, and opens the caller's link with the sealed answer. Opened with no link, it only makes sure the
 * provider's key and binding exist.
 *
 * <p>The request arrives in the fragment, which a browser never sends to the server, so if the
 * provider weren't installed the domain's web server would not see it either.
 */
public final class HandoffActivity extends Activity {
    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        try {
            EchoProvider provider = EchoProvider.get(this);
            Uri link = getIntent().getData();
            if (link != null) {
                URI answer = provider.responder.handleRequest(
                        URI.create(link.toString()), provider.guest, EchoProvider.IDENTITY, this::authorize, 60, Instant.now());
                Intent open = new Intent(Intent.ACTION_VIEW, Uri.parse(answer.toString()))
                        .addCategory(Intent.CATEGORY_BROWSABLE);
                // The answer goes to the caller's app or nowhere, never to a browser's history.
                if (Build.VERSION.SDK_INT >= 30) open.addFlags(Intent.FLAG_ACTIVITY_REQUIRE_NON_BROWSER);
                startActivity(open);
            }
        } catch (MobilePeerException e) {
            // A link this provider can't open (another key, tampered, expired, replayed) gets no
            // answer: there is no caller it could trust to send one to.
            Log.w("ext-handoff", "refused a handoff: " + e.getMessage());
        } catch (Exception e) {
            Log.e("ext-handoff", "provider failed", e);
        }
        finish();
    }

    /**
     * Who may call. The caller is the key that signed the request. A provider keeps the keys the user
     * approved, and for an unknown one shows its own approval screen before answering; the example
     * admits any caller to its one operation.
     */
    private void authorize(HandoffPeer.CallerContext caller) throws MobilePeerException {
        if (!"example.echo".equals(caller.contractName()) || !"echo".equals(caller.operation())) {
            throw new MobilePeerException(MobilePeerException.DENIED);
        }
    }
}
