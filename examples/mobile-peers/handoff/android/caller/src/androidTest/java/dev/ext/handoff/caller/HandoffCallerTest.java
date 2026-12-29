package dev.ext.handoff.caller;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertTrue;
import static org.junit.Assert.fail;

import android.app.UiAutomation;
import android.content.Context;
import android.os.ParcelFileDescriptor;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.test.platform.app.InstrumentationRegistry;
import io.ext.peer.HandoffCrypto;
import io.ext.peer.MobilePeerException;
import java.io.ByteArrayOutputStream;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.List;
import org.json.JSONObject;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;

/**
 * The caller app against the installed provider app by App Links: the request leaves in one link and
 * the answer comes back in another, with no Binder, no shared storage and no server in between.
 */
@RunWith(AndroidJUnit4.class)
public final class HandoffCallerTest {
    private static final String PROVIDER = "dev.ext.handoff.provider";
    private static final String CALLER = "dev.ext.handoff.caller";

    private HandoffCaller caller;
    private JSONObject binding;

    @Before
    public void setUp() throws Exception {
        Context context = InstrumentationRegistry.getInstrumentation().getTargetContext();
        String domain = context.getString(R.string.handoff_domain);
        // Without a domain that serves assetlinks.json, Android cannot verify either app, and an
        // https link to an unverified app opens the browser. The emulator lets adb approve each app
        // for the domain by hand (STATE_APPROVED, 2): this skips verification, which only a real
        // domain gives. Each app claims its own path, so one domain routes to both.
        for (String pkg : List.of(PROVIDER, CALLER)) {
            shell("pm set-app-links --package " + pkg + " 2 " + domain);
            String links = shell("pm get-app-links " + pkg);
            assertTrue(pkg + " approved for " + domain + ":\n" + links, links.contains(domain + ": approved"));
        }
        // The provider makes its key and writes its binding on first start. A caller learns it by
        // pairing or from a directory; here the test plays that part and reads it from the provider.
        shell("am start -W -n " + PROVIDER + "/.HandoffActivity");
        String json = "";
        for (int i = 0; i < 50 && json.isEmpty(); i++) {
            json = shell("run-as " + PROVIDER + " cat files/handoff-binding.json").trim();
            if (!json.startsWith("{")) {
                json = "";
                Thread.sleep(100);
            }
        }
        assertTrue("the provider wrote its binding", json.startsWith("{"));
        caller = new HandoffCaller(context);
        binding = caller.select(List.of(new JSONObject(json)));
    }

    @Test
    public void aRequestLinkAndAnAnswerLink() throws Exception {
        assertEquals("universal_link", binding.getJSONObject("transport").getString("kind"));
        assertEquals("hello by link", caller.echo(binding, "hello by link", 20_000));
    }

    @Test
    public void theLinkStartsAStoppedProvider() throws Exception {
        shell("am force-stop " + PROVIDER);
        assertTrue("the provider is not running", shell("pidof " + PROVIDER).trim().isEmpty());
        assertEquals("wake up", caller.echo(binding, "wake up", 20_000));
    }

    @Test
    public void aRequestSealedToAnotherKeyGetsNoAnswer() throws Exception {
        // The binding names a key the provider does not hold: it cannot open the request, so it
        // sends nothing back, and the caller learns only that no answer came in time.
        JSONObject wrong = new JSONObject(binding.toString());
        wrong.getJSONObject("transport").put("publicKey", new HandoffCrypto.IdentityKey().publicKeyBase64URL());
        try {
            caller.echo(wrong, "for someone else", 8_000);
            fail("a request the provider cannot open must not be answered");
        } catch (MobilePeerException e) {
            assertEquals(MobilePeerException.codeName(e.status()), MobilePeerException.TIMEOUT, e.status());
        }
    }

    private static String shell(String command) throws IOException {
        UiAutomation automation = InstrumentationRegistry.getInstrumentation().getUiAutomation();
        ParcelFileDescriptor fd = automation.executeShellCommand(command);
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        try (FileInputStream in = new ParcelFileDescriptor.AutoCloseInputStream(fd)) {
            byte[] buf = new byte[8192];
            for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
        }
        return out.toString(StandardCharsets.UTF_8.name());
    }
}
