package io.ext.peer;

import io.ext.guest.EngineServices;
import io.ext.guest.GuestException;
import java.nio.charset.StandardCharsets;
import java.util.List;

/** Thin wrappers over the pure C mobile peer services in {@code lib/pledge/src/services.c}. */
public final class MobilePeerServices {
    private MobilePeerServices() {}

    public static byte[] call(String operation, byte[] input) throws MobilePeerException {
        try {
            return EngineServices.call(operation, input);
        } catch (GuestException e) {
            throw new MobilePeerException(e.status());
        }
    }

    public static byte[] validateHandoffOuter(byte[] envelope, byte[] policy) throws MobilePeerException {
        StringBuilder sb = new StringBuilder();
        sb.append("{\"envelope\":").append(new String(envelope, StandardCharsets.UTF_8));
        if (policy != null) {
            sb.append(",\"policy\":").append(new String(policy, StandardCharsets.UTF_8));
        }
        sb.append('}');
        return call("handoff.outer.validate", sb.toString().getBytes(StandardCharsets.UTF_8));
    }

    public static byte[] validateHandoffRequest(byte[] request, byte[] descriptor, byte[] policy) throws MobilePeerException {
        StringBuilder sb = new StringBuilder();
        sb.append("{\"request\":").append(new String(request, StandardCharsets.UTF_8));
        if (descriptor != null) {
            sb.append(",\"descriptor\":").append(new String(descriptor, StandardCharsets.UTF_8));
        }
        if (policy != null) {
            sb.append(",\"policy\":").append(new String(policy, StandardCharsets.UTF_8));
        }
        sb.append('}');
        return call("handoff.request.validate", sb.toString().getBytes(StandardCharsets.UTF_8));
    }

    public static byte[] validateHandoffResponse(
            byte[] response,
            String requestID,
            String nonce,
            String expectedDescriptorDigest,
            byte[] policy) throws MobilePeerException {
        StringBuilder sb = new StringBuilder();
        sb.append("{\"response\":").append(new String(response, StandardCharsets.UTF_8));
        sb.append(",\"requestID\":");
        PeerJson.quote(sb, requestID);
        sb.append(",\"nonce\":");
        PeerJson.quote(sb, nonce);
        if (expectedDescriptorDigest != null) {
            sb.append(",\"expectedDescriptorDigest\":");
            PeerJson.quote(sb, expectedDescriptorDigest);
        }
        if (policy != null) {
            sb.append(",\"policy\":").append(new String(policy, StandardCharsets.UTF_8));
        }
        sb.append('}');
        return call("handoff.response.validate", sb.toString().getBytes(StandardCharsets.UTF_8));
    }

    public static byte[] validateBinding(byte[] binding) throws MobilePeerException {
        return call("mobile.peer.binding.validate", binding);
    }

    public static byte[] selectPeer(List<byte[]> candidates, byte[] requirement, byte[] policy) throws MobilePeerException {
        StringBuilder sb = new StringBuilder();
        sb.append("{\"candidates\":[");
        for (int i = 0; i < candidates.size(); i++) {
            if (i > 0) sb.append(',');
            sb.append(new String(candidates.get(i), StandardCharsets.UTF_8));
        }
        sb.append("],\"requirement\":").append(new String(requirement, StandardCharsets.UTF_8));
        if (policy != null) {
            sb.append(",\"policy\":").append(new String(policy, StandardCharsets.UTF_8));
        }
        sb.append('}');
        return call("mobile.peer.select", sb.toString().getBytes(StandardCharsets.UTF_8));
    }

    /** An {@code ext.peer.directory/v1} {@code list} request, validated. */
    public static byte[] validateDirectoryRequest(byte[] request) throws MobilePeerException {
        return call("peer.directory.request.validate", request);
    }

    /**
     * The directory's answer to {@code request} from the records it holds, each introduced in the
     * name of {@code directory} (its own identity), up to the request's limit and, with a non-null
     * {@code maxBytes}, as many as fit.
     */
    public static byte[] answerDirectory(byte[] directory, byte[] request, List<byte[]> records, Integer maxBytes)
            throws MobilePeerException {
        StringBuilder sb = new StringBuilder();
        sb.append("{\"directory\":").append(new String(directory, StandardCharsets.UTF_8));
        sb.append(",\"request\":").append(new String(request, StandardCharsets.UTF_8));
        sb.append(",\"bindings\":[");
        for (int i = 0; i < records.size(); i++) {
            if (i > 0) sb.append(',');
            sb.append(new String(records.get(i), StandardCharsets.UTF_8));
        }
        sb.append(']');
        if (maxBytes != null) sb.append(",\"maxBytes\":").append(maxBytes.intValue());
        sb.append('}');
        return call("peer.directory.answer", sb.toString().getBytes(StandardCharsets.UTF_8));
    }

    /**
     * The consumer's checks of a directory's answer ({@code docs/peer-directory.md}, steps 1 to 3),
     * where {@code directory} is the identity of the consumer's own binding to the directory.
     */
    public static byte[] checkDirectoryResult(byte[] directory, byte[] request, byte[] result) throws MobilePeerException {
        String sb = "{\"directory\":" + new String(directory, StandardCharsets.UTF_8)
                + ",\"request\":" + new String(request, StandardCharsets.UTF_8)
                + ",\"result\":" + new String(result, StandardCharsets.UTF_8) + '}';
        return call("peer.directory.result.check", sb.getBytes(StandardCharsets.UTF_8));
    }
}
