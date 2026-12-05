package dev.ext.published;

import android.content.Context;
import android.util.Log;
import androidx.test.platform.app.InstrumentationRegistry;
import java.util.List;
import java.util.concurrent.atomic.AtomicReference;
import org.junit.Test;

public class PublishedCheckTest {
    @Test
    public void attachedWebViewFromThePublishedAar() throws Throwable {
        Context context = InstrumentationRegistry.getInstrumentation().getTargetContext();
        AtomicReference<Throwable> failure = new AtomicReference<>();
        AtomicReference<List<String>> profiles = new AtomicReference<>();
        InstrumentationRegistry.getInstrumentation().runOnMainSync(() -> {
            try {
                profiles.set(PublishedCheck.run(context));
            } catch (Throwable t) {
                failure.set(t);
            }
        });
        if (failure.get() != null) throw failure.get();
        Log.i("PublishedCheck", "PASS attached WebView profiles: " + profiles.get());
    }
}
