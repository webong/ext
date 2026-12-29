package dev.ext.peers.caller;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;
import static org.junit.Assert.fail;

import android.content.Context;
import android.os.ParcelFileDescriptor;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.test.platform.app.InstrumentationRegistry;
import io.ext.peer.MobilePeerException;
import java.io.ByteArrayOutputStream;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.List;
import org.json.JSONObject;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;

/** The caller app against the installed provider app, two processes and two packages. */
@RunWith(AndroidJUnit4.class)
public final class EchoCallerTest {
    private static final String PROVIDER = "dev.ext.peers.provider";

    private EchoCaller caller;

    @Before
    public void setUp() {
        Context context = InstrumentationRegistry.getInstrumentation().getTargetContext();
        caller = new EchoCaller(context);
    }

    @Test
    public void findsPinsAndCallsTheProvider() throws Exception {
        List<JSONObject> bindings = caller.bindings();
        assertEquals("one provider of example.echo/v1", 1, bindings.size());
        JSONObject chosen = caller.select(bindings, false);
        assertEquals(PROVIDER, chosen.getJSONObject("transport").getString("packageName"));
        assertEquals("hello", caller.echo(chosen, "hello"));
    }

    @Test
    public void aSessionCarriesWhatOneTransactionCannot() throws Exception {
        JSONObject chosen = caller.select(caller.bindings(), true);
        String big = repeat('x', 300 * 1024);
        try {
            caller.echo(chosen, big);
            fail("a 300 KiB unary call must not fit in one Binder transaction");
        } catch (MobilePeerException e) {
            assertEquals(MobilePeerException.INVALID, e.status());
        }
        assertEquals(big, caller.echoOverSession(chosen, big));
    }

    @Test
    public void theProvidersRefusalArrivesWithItsCode() throws Exception {
        JSONObject chosen = caller.select(caller.bindings(), true);
        String part = repeat('y', 100 * 1024);
        // The question fits in one transaction and the 300 KiB answer does not, so the provider
        // refuses it with too_large, which tells the caller to use a session rather than that it
        // is not allowed.
        try {
            caller.echo(chosen, part, 3);
            fail("a 300 KiB answer must not fit in one Binder transaction");
        } catch (MobilePeerException e) {
            assertEquals(MobilePeerException.codeName(e.status()), MobilePeerException.TOO_LARGE, e.status());
        }
        assertEquals(part + part + part, caller.echoOverSession(chosen, part, 3));
    }

    @Test
    public void aWrongPinIsRefusedBeforeBinding() throws Exception {
        JSONObject chosen = caller.select(caller.bindings(), false);
        String service = chosen.getJSONObject("transport").getString("serviceClass");
        try {
            caller.connect(PROVIDER, service, repeat('0', 64)).close();
            fail("a provider signed by another certificate must be refused");
        } catch (MobilePeerException e) {
            assertEquals(MobilePeerException.DENIED, e.status());
        }
    }

    @Test
    public void bindingStartsAProviderTheSystemKilled() throws Exception {
        JSONObject chosen = caller.select(caller.bindings(), false);
        // Nothing is bound now, so the provider is a cached background process the system may kill.
        shell("am kill " + PROVIDER);
        for (int i = 0; i < 50 && !pid().isEmpty(); i++) Thread.sleep(100);
        assertTrue("the provider's process is gone", pid().isEmpty());
        assertEquals("woken", caller.echo(chosen, "woken"));
        assertFalse("binding started it again", pid().isEmpty());
    }

    // String.repeat and InputStream.readAllBytes need API 33; the apps run from API 24.
    private static String repeat(char c, int n) {
        char[] chars = new char[n];
        Arrays.fill(chars, c);
        return new String(chars);
    }

    private static String pid() throws IOException {
        return shell("pidof " + PROVIDER).trim();
    }

    private static String shell(String command) throws IOException {
        ParcelFileDescriptor fd = InstrumentationRegistry.getInstrumentation().getUiAutomation().executeShellCommand(command);
        try (FileInputStream in = new ParcelFileDescriptor.AutoCloseInputStream(fd)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[4096];
            for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
            return out.toString(StandardCharsets.UTF_8.name());
        }
    }
}
