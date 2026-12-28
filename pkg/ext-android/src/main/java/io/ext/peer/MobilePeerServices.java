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
}
