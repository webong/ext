package io.ext.peer;

import io.ext.guest.Contract;
import io.ext.guest.ContractRef;
import io.ext.guest.Handler;
import io.ext.guest.Operation;
import io.ext.guest.RemoteError;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;

/**
 * {@code ext.peer.directory/v1} ({@code docs/peer-directory.md}): an app that introduces the peers
 * it knows to other apps. A directory is an ordinary peer serving {@code list}, reached over any of
 * the five transports; the consumer holds its own binding to it.
 *
 * <p>A directory introduces and does not vouch. What a consumer gets from {@link #introductions} is
 * an observation: it records each record beside the ones it made first-hand, connects to the peer
 * over the record's own transport before first use (which holds the peer to the record's pins and
 * {@code descriptorDigest}), and puts it through the same review and consent as any peer.
 * {@code mobile.peer.select} never lets an introduced record stand in for a first-hand one.
 */
public final class PeerDirectory {
    public static final ContractRef CONTRACT = new ContractRef("ext.peer.directory", "v1");
    public static final String OPERATION = "list";
    /** A {@code list} request is at most this many bytes ({@code too_large}). */
    public static final int MAX_REQUEST_BYTES = 4096;

    private PeerDirectory() {}

    /** Where a directory keeps the records it introduces; read on each call. */
    @FunctionalInterface
    public interface Records {
        List<byte[]> get() throws Exception;
    }

    /** The checked records of a directory's answer, and whether it held more than it returned. */
    public record Introductions(List<byte[]> records, boolean truncated) {}

    /** The {@code ext.peer.directory/v1} contract a directory's descriptor declares. */
    public static Contract contract() {
        return new Contract(CONTRACT.name(), CONTRACT.version(), List.of(new Operation(OPERATION)));
    }

    /**
     * The handler a directory serves {@code list} with. {@code directory} is the directory's own
     * identity (JSON), in whose name every record is introduced; {@code maxBytes}, when not null,
     * bounds the answer for a transport that carries little, such as a handoff. A bad request fails
     * {@code invalid} or {@code too_large}, which the consumer sees; a bad record of the directory's
     * own is its own fault and stays private.
     */
    public static Handler handler(byte[] directory, Integer maxBytes, Records records) {
        byte[] self = directory.clone();
        return call -> {
            byte[] payload = call.payload();
            byte[] request = payload.length == 0 || Arrays.equals(payload, "null".getBytes(StandardCharsets.UTF_8))
                    ? "{}".getBytes(StandardCharsets.UTF_8)
                    : payload;
            if (request.length > MAX_REQUEST_BYTES) {
                throw new RemoteError("too_large", "a list request is at most 4 KiB");
            }
            try {
                MobilePeerServices.validateDirectoryRequest(request);
            } catch (MobilePeerException e) {
                throw new RemoteError("invalid", "not an ext.peer.directory/v1 list request");
            }
            return MobilePeerServices.answerDirectory(self, request, records.get(), maxBytes);
        };
    }

    /**
     * The records a directory's answer introduces, after the consumer's checks
     * ({@code docs/peer-directory.md}, steps 1 to 3): {@code directory} is the identity of the
     * consumer's own binding to the directory, never what the directory says about itself. The
     * answer is taken or refused as a whole: {@code invalid} for a record that is not a valid binding
     * or carries no {@code introducedBy}, {@code mismatch} for one introduced in another name or
     * outside the filter.
     */
    public static Introductions introductions(byte[] result, byte[] directory, byte[] request) throws MobilePeerException {
        byte[] checked = MobilePeerServices.checkDirectoryResult(directory, request, result);
        Map<String, Object> object = PeerJson.asObject(PeerJson.parse(checked));
        List<Object> bindings = object == null ? null : PeerJson.asArray(object.get("bindings"));
        if (bindings == null || !(object.get("truncated") instanceof Boolean truncated)) {
            throw new MobilePeerException(MobilePeerException.INVALID);
        }
        List<byte[]> records = new ArrayList<>(bindings.size());
        for (Object b : bindings) records.add(PeerJson.encodeBytes(b));
        return new Introductions(List.copyOf(records), truncated);
    }
}
