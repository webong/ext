package dev.ext.handoff.caller;

import android.app.Activity;
import android.net.Uri;
import android.os.Bundle;
import java.net.URI;

/** Opened by the provider's answer, https://&lt;domain&gt;/caller/callback#ext=&lt;sealed answer&gt;. */
public final class CallbackActivity extends Activity {
    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        Uri link = getIntent().getData();
        if (link != null) HandoffCaller.answers.offer(URI.create(link.toString()));
        finish();
    }
}
