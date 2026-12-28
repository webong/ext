import io.ext.guest.Call;
import io.ext.guest.Contract;
import io.ext.guest.Descriptor;
import io.ext.guest.Guest;
import io.ext.guest.Identity;
import io.ext.guest.JsonLine;
import io.ext.guest.Operation;
import io.ext.guest.RemoteError;
import java.util.List;

/**
 * The ext.conformance/v1 fixture every language implements, run as a JSON-line
 * guest process so the shared Go suite can check it.
 */
public final class ConformanceGuest {
    private ConformanceGuest() {}

    public static void main(String[] args) throws Exception {
        Descriptor descriptor = new Descriptor(
                new Identity("ext/conformance", "fixture-1"),
                List.of(new Contract("ext.conformance", "v1", List.of(
                        new Operation("echo"), new Operation("wait"),
                        new Operation("private-error"), new Operation("public-error")))));
        try (Guest guest = new Guest(descriptor, ConformanceGuest::handle)) {
            JsonLine.serveStdio(guest);
        }
    }

    static byte[] handle(Call call) throws Exception {
        switch (call.operation()) {
            case "wait":
                while (true) {
                    call.checkDeadline();
                    Thread.sleep(1);
                }
            case "private-error":
                throw new IllegalStateException("secret internal detail");
            case "public-error":
                throw new RemoteError("busy", "try later", 10);
            default:
                return call.payload();
        }
    }
}
