package dev.other.visitor;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

import android.os.ParcelFileDescriptor;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.test.platform.app.InstrumentationRegistry;
import dev.ext.relay.RelayClient;
import java.io.ByteArrayOutputStream;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import org.junit.Before;
import org.junit.BeforeClass;
import org.junit.FixMethodOrder;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.junit.runners.MethodSorters;

/**
 * Another vendor's app gets answers from the provider through the user's service, which wakes the
 * provider with a push (relay-service/relay.py --adb, playing a high-priority FCM message). The
 * provider is in the background, then its process is gone, then the device dozes, then the user has
 * force-stopped it. The tests run in that order, since a force-stopped provider stays so until
 * opened.
 */
@RunWith(AndroidJUnit4.class)
@FixMethodOrder(MethodSorters.NAME_ASCENDING)
public final class VisitorTest {
    private static final String PROVIDER = Visitor.PROVIDER;
    /** How long a visitor in front waits for an answer, as the iOS one does. */
    private static final int WAIT_SECONDS = 25;

    private Visitor visitor;

    /** The user opens the provider once, which registers it with the service, and leaves it. */
    @BeforeClass
    public static void openTheProviderOnce() throws Exception {
        openProvider();
        for (int i = 0; i < 100; i++) {
            try {
                RelayClient.publicKey(PROVIDER);
                break;
            } catch (RelayClient.Failure e) {
                Thread.sleep(100);
            }
        }
        RelayClient.publicKey(PROVIDER);
        shell("input keyevent KEYCODE_HOME");
    }

    @Before
    public void setUp() throws Exception {
        visitor = new Visitor(InstrumentationRegistry.getInstrumentation().getTargetContext());
        assertNull("no request of an earlier test still waits", visitor.collect(0));
    }

    @Test
    public void t1_aProviderInTheBackgroundAnswers() throws Exception {
        visitor.ask("hello from another vendor");
        assertEquals("hello from another vendor", visitor.collect(WAIT_SECONDS));
    }

    @Test
    public void t2_thePushStartsAProviderTheSystemKilled() throws Exception {
        shell("am kill " + PROVIDER);
        for (int i = 0; i < 50 && !pid().isEmpty(); i++) Thread.sleep(100);
        assertTrue("the provider's process is gone", pid().isEmpty());
        visitor.ask("woken from nothing");
        assertEquals("woken from nothing", visitor.collect(WAIT_SECONDS));
        assertFalse("the push started it again", pid().isEmpty());
    }

    @Test
    public void t3_thePushReachesAProviderInDoze() throws Exception {
        shell("am kill " + PROVIDER);
        // The push of the test before let the provider past Doze for a few seconds; end that now.
        shell("cmd deviceidle tempwhitelist -r " + PROVIDER);
        shell("dumpsys battery unplug");
        // An AOSP emulator image ships with Doze turned off (config_enableAutoPowerModes); a phone
        // and a Google APIs image have it on. Turn it on for the test where it is off.
        boolean wasOff = shell("dumpsys deviceidle enabled deep").trim().equals("0");
        if (wasOff) shell("dumpsys deviceidle enable deep");
        try {
            String state = shell("dumpsys deviceidle force-idle deep");
            assertTrue("the device dozes: " + state, state.contains("Now forced in to deep idle mode"));
            // Doze cuts the provider off the network, the service included, so the push's allowance
            // is what lets it answer. The visitor is not cut off: it runs as the instrumented process,
            // which Android ranks with a foreground service. It plays a caller on another device.
            // Android applies the block a moment after the device goes idle.
            String blocked = networkBlock(PROVIDER);
            for (int i = 0; i < 200 && blocked != null && !blocked.contains("effective=DOZE"); i++) {
                Thread.sleep(100);
                blocked = networkBlock(PROVIDER);
            }
            if (blocked != null) {
                assertTrue("Doze blocks the provider: " + blocked + "; network policy " + grep(shell("dumpsys netpolicy"), "Device idle")
                                + "; deviceidle " + grep(shell("dumpsys deviceidle"), "mState=", "mForceIdle", "mDeepEnabled"),
                        blocked.contains("effective=DOZE"));
            }
            visitor.ask("woken in doze");
            assertEquals("woken in doze", visitor.collect(WAIT_SECONDS));
        } finally {
            shell("dumpsys deviceidle unforce");
            if (wasOff) shell("dumpsys deviceidle disable deep");
            shell("dumpsys battery reset");
        }
    }

    @Test
    public void t4_aForceStoppedProviderWaitsForTheUser() throws Exception {
        shell("am force-stop " + PROVIDER);
        visitor.ask("after the user opens it");
        // Android delivers nothing to a force-stopped app, so the request waits at the service.
        assertNull("no answer while it is force-stopped", visitor.collect(8));
        assertEquals(1, visitor.waiting());
        // Opening it answers what waited.
        openProvider();
        assertEquals("after the user opens it", visitor.collect(WAIT_SECONDS));
        shell("input keyevent KEYCODE_HOME");
    }

    private static void openProvider() throws IOException {
        shell("am start -W -n " + PROVIDER + "/.MainActivity");
    }

    /**
     * The app's record in Android 13's network policy dump ({@code blocked_state={blocked=DOZE,
     * allowed=NONE,effective=DOZE}}), or null where the dump has no such record.
     */
    private static String networkBlock(String app) throws IOException {
        String listed = shell("pm list packages -U " + app);
        int at = listed.indexOf("uid:");
        if (at < 0) return null;
        String uid = listed.substring(at + 4).trim().split("\\s+")[0];
        for (String line : shell("dumpsys netpolicy").split("\n")) {
            if (!line.trim().startsWith("UID=" + uid + " ")) continue;
            int at2 = line.indexOf("blocked_state={");
            if (at2 < 0 || !line.contains("effective=")) return null;
            return line.substring(at2).trim();
        }
        return null;
    }

    /** The lines of a dump that contain any of the given words, joined. */
    private static String grep(String dump, String... words) {
        StringBuilder out = new StringBuilder();
        for (String line : dump.split("\n")) {
            for (String word : words) {
                if (line.contains(word)) {
                    out.append(line.trim()).append(" | ");
                    break;
                }
            }
        }
        return out.toString();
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
